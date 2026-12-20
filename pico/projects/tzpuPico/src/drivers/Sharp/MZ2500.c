/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ2500.c
// Created:         May 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Sharp MZ-2500 (Super MZ)
//                  This file contains setup and drivers to mimic a Sharp MZ-2500 machine internally to
//                  increase speed through use of internal RAM and provide virtual expansion drivers.
//
//                  Key features vs MZ-2000/MZ-80B:
//                    - 8-page MMU (ports B4h/B5h): each 8K page independently mapped to any of
//                      ~64 memory blocks (128K main RAM, 64K GVRAM, 32K IPL ROM, text VRAM, etc.)
//                    - Graphics controller (BCh-BFh): custom G-CRTC, pass-through to physical
//                    - CRT controller (F4h-F7h): expanded registers, compatibility mode select
//                    - OPN YM2203 (C8h/C9h): FM+PSG sound, GPIO for system control
//                    - MB8876 FDC at D8h-DEh: same interface, 3.5" 640KB drives
//                    - Compatibility modes: MZ-2000/MZ-80B via CRT register 0Fh
//                    - No PIT emulation — physical PIT provides accurate timing
//
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         May 2026 v1.0 - Initial write based on MZ2000/MZ80B drivers.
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
#include "drivers/Sharp/MZ1E30.h"
#include "drivers/Sharp/CMT.h"
#include "drivers/Sharp/MZ2500.h"

// Map to contain interface name against method to initialise it.
static t_InterfaceFuncMap interfaceFuncMap[] = {
    {"CMT", false, CMT_Init, CMT_Reset, CMT_PollCB, CMT_TaskProcessor},  // Virtual cassette (controlled family).
    {"MZ-8BFI",   false, MZ8BFI_Init,    MZ8BFI_Reset,    MZ8BFI_PollCB,    MZ8BFI_TaskProcessor},
    {"E0054PA",   false, MZ8BFI_Init,    MZ8BFI_Reset,    MZ8BFI_PollCB,    MZ8BFI_TaskProcessor},
    {"MZ-1E14",   false, MZ1E14_Init,    MZ1E14_Reset,    MZ1E14_PollCB,    MZ1E14_TaskProcessor},
    {"MZ-1E19",   false, MZ1E19_Init,    MZ1E19_Reset,    MZ1E19_PollCB,    MZ1E19_TaskProcessor},
    {"MZ-1R12",   false, MZ1R12_Init,    MZ1R12_Reset,    MZ1R12_PollCB,    MZ1R12_TaskProcessor},
    {"MZ-1R18",   false, MZ1R18_Init,    MZ1R18_Reset,    MZ1R18_PollCB,    MZ1R18_TaskProcessor},
    {"MZ-1R23",   false, MZ1R23_Init,    MZ1R23_Reset,    MZ1R23_PollCB,    MZ1R23_TaskProcessor},
    {"MZ-1R37",   false, MZ1R37_Init,    MZ1R37_Reset,    MZ1R37_PollCB,    MZ1R37_TaskProcessor},
    {"PIO-3034",  false, PIO3034_Init,   PIO3034_Reset,   PIO3034_PollCB,   PIO3034_TaskProcessor},
    {"Celestite", false, Celestite_Init,  Celestite_Reset,  Celestite_PollCB,  Celestite_TaskProcessor},
    {"MZ-1E30",   false, MZ1E30_Init,    MZ1E30_Reset,    MZ1E30_PollCB,    MZ1E30_TaskProcessor},
};
static const size_t interfaceFuncMapSize = sizeof(interfaceFuncMap) / sizeof(interfaceFuncMap[0]);

// Z80 /RESET pin (GPIO 38) — used for physical reset pulse during NST.
#ifndef Z80_PIN_RESET
#define Z80_PIN_RESET 38
#endif

// MZ-2500 driver state.
static bool     mz2500IsPhysical   = false;
static bool     mz2500BootMode     = true;   // True = BST (IPL ROM), False = NST (all RAM).
static bool     mz2500SoftReset    = false;
static uint8_t  mz2500PpiC        = 0;       // 8255 PPI Port C value (BST/NST tracking).

// Write-through mode: run physical bus cycles but mirror all reads/writes to PSRAM.
// Enabled by MZ2500_WRITE_THROUGH define + physical mode config. Used for diagnosing
// virtual mode divergence: boot in physical mode, then dump PSRAM to see correct state.
#ifdef MZ2500_WRITE_THROUGH
static bool     mz2500WriteThrough = true;
#else
static bool     mz2500WriteThrough = false;
#endif

// MMU/IO trace ring buffer — for debugging virtual mode hangs.
#define MZ2500_TRACE_SZ 256
static struct {
    uint8_t  type;   // 'M'=MMU, 'P'=PPI, 'C'=CRT, 'O'=PIO, 'R'=reset, 'B'=BST/NST
    uint8_t  port;
    uint8_t  val;
    uint8_t  extra;  // page for MMU, bit for PPI, mode for CRT
    uint16_t pc;     // Z80 PC at time of event
} mz2500Trace[MZ2500_TRACE_SZ];
static int mz2500TraceHead = 0;
static int mz2500TraceCount = 0;
static t_Z80CPU *mz2500TraceCpu = NULL;

static void __func_in_RAM(mz2500Log)(uint8_t type, uint8_t port, uint8_t val, uint8_t extra)
{
    uint16_t pc = mz2500TraceCpu ? Z80_PC(mz2500TraceCpu->_Z80) : 0;
    mz2500Trace[mz2500TraceHead] = (typeof(mz2500Trace[0])){type, port, val, extra, pc};
    mz2500TraceHead = (mz2500TraceHead + 1) % MZ2500_TRACE_SZ;
    mz2500TraceCount++;
}
static uint8_t  mz2500PioA        = 0;       // Z80 PIO Port A value (compat VRAM tracking).
static uint8_t  mz2500CompatMode   = MZ2500_MODE_NATIVE;

// MMU state.
static uint8_t  mz2500MmuPage[MZ2500_MMU_PAGES];  // Current block mapped to each 8K page.
static uint8_t  mz2500MmuSelectReg = 0;            // Port B4h: page select register.

// CRT controller state.
static uint8_t  mz2500CrtRegAddr   = 0;       // CRT register address latch (F4h).

// Compatibility mode VRAM state.
static bool     mz2500VramDisp     = false;    // PIO A7 (DISP) in compat mode.
static bool     mz2500VramHclg     = false;    // PIO A6 (HCLG) in compat mode.
static uint8_t  mz2500CompatSavedPages[MZ2500_MMU_PAGES];  // Saved MMU pages for VRAM overlay restore.

// Interrupt controller state tracking.
static uint8_t  mz2500IcEnable     = 0;       // C6h lower nibble: enable bits (VBLKIE|TMIE|PRTIE|RTCIE)
static uint8_t  mz2500IcVsen       = 0;       // C6h upper nibble: vector select
static uint8_t  mz2500IcVecTimer   = 0xFF;    // Timer interrupt vector (from C7h when VSEN=4)
static uint8_t  mz2500IcVecVblank  = 0xFF;    // VBLANK interrupt vector
static bool     mz2500PhysMemSynced = false;   // True after physical→virtual memory sync

// INT gating: one-shot suppression counter for virtual mode.
// Prevents premature interrupts during init when the game uses an I value with
// no valid vector table. Counter always increments (time-based); once it reaches
// the threshold, interrupts are allowed forever.
static uint32_t mz2500IntDelayCount = 0;

// RETI/INTA diagnostic counters.
static uint32_t mz2500RetiCount  = 0;
static uint32_t mz2500IntaCount  = 0;
static uint8_t  mz2500LastVector = 0xFF;

// Track which blocks have been mapped (for diagnosing loading issues).
static uint64_t mz2500BlockMapped = 0;  // Bit N set = block N was mapped to a page at least once.

// Generate a physical RETI bus sequence (ED 4D as two M1 cycles).
// The gate array IC uses Z80 daisy-chain RETI detection to clear in_service.
// Plant ED 4D in physical RAM at SP-2 (guaranteed writable RAM since the stack
// must be there), fetch via M1, then restore. We avoid fixed address 0x0000
// because the IPL may remap page 0 via the MMU to VRAM/ROM, where writes
// are silently discarded and M1 fetches read garbage.
static void __not_in_flash_func(mz2500PhysicalReti)(t_Z80CPU *cpu)
{
    uint16_t addr = cpu->_Z80.sp.uint16_value - 2;
    uint8_t save0 = Z80CPU_readPhysicalMem(cpu, addr);
    uint8_t save1 = Z80CPU_readPhysicalMem(cpu, addr + 1);
    Z80CPU_writePhysicalMem(cpu, addr, 0xED);
    Z80CPU_writePhysicalMem(cpu, addr + 1, 0x4D);
    Z80CPU_fetchPhysicalMem(cpu, addr);
    Z80CPU_fetchPhysicalMem(cpu, addr + 1);
    Z80CPU_writePhysicalMem(cpu, addr, save0);
    Z80CPU_writePhysicalMem(cpu, addr + 1, save1);
    mz2500RetiCount++;
}

// MZ-2500 INTA handler — replaces the core Z80CPU_readIntAck via cpu->_Z80.inta.
// After the core INTA processes the interrupt, immediately generate a physical RETI
// bus sequence. The MZ-2500 gate array IC tracks in_service state (CSP confirmed).
// Many programs (especially MS-DOS) use RET instead of RETI in their ISRs, which
// never clears in_service. By generating RETI after every INTA, we ensure the IC
// is always ready for the next interrupt.
uint8_t __not_in_flash_func(MZ2500_readIntAck)(void *context, uint16_t address)
{
    t_Z80CPU *cpu = (t_Z80CPU *) context;

    // Call the core INTA handler (fetches vector from physical IC, logs, etc.)
    uint8_t vector = Z80CPU_readIntAck(context, address);

    // Track for diagnostics.
    mz2500IntaCount++;
    mz2500LastVector = vector;

    // Immediately clear IC in_service so the next interrupt can fire
    // regardless of whether the ISR ends with RETI or RET.
    mz2500PhysicalReti(cpu);

    return vector;
}

// MZ-2500 fetchByte wrapper — replaces the core Z80CPU_fetchByte via cpu->_Z80.fetch.
// Calls the original fetchByte, then applies INT gating in virtual mode.
// In physical mode this wrapper is NOT installed (core fetchByte used directly).
//
// The core fetchByte calls z80_int with the raw /INT pin state. Our wrapper
// overrides that by calling z80_int(false) during the suppression window,
// preventing premature interrupts while the game has a temporary I value.
//
// At the END of the suppression window, generate a physical RETI to clear any
// IC in_service state that accumulated from early INTAs (the wrong ISR at I=0x02
// executes RET not RETI, so in_service is never cleared by normal RETI flow).
uint8_t __not_in_flash_func(MZ2500_fetchByte)(void *context, uint16_t address)
{
    t_Z80CPU *cpu = (t_Z80CPU *) context;

    // Call the original core fetchByte (reads memory, polls z80_int, SERVICE_REQUESTS).
    uint8_t data = Z80CPU_fetchByte(context, address);

    // INT suppression DISABLED — let all interrupts through including
    // during the I=0x02 phase.  The ISR at the temporary vector address
    // (IPL ROM or loaded code) is expected to handle and return safely.
    // Previous suppression caused MS-DOS to miss critical timer interrupts
    // needed for screen clear and cursor blink.
    if (mz2500IntDelayCount == 0)
        mz2500IntDelayCount = 6000000;  // Mark as past threshold (for RETI handler check).

    return data;
}

// MZ-2500 RETI handler — replaces the default Z80CPU_reti via cpu->_Z80.reti.
// In virtual mode, the gate array IC tracks in_service state. Without a physical
// RETI sequence (ED 4D on M1 cycles), in_service is never cleared and no further
// interrupts can fire.
// Signature matches Z80 library callback: void (*)(void *context).
void __not_in_flash_func(MZ2500_retiHandler)(void *context)
{
    t_Z80CPU *cpu = (t_Z80CPU *) context;

    // In virtual mode, generate physical RETI bus sequence.
    if (!mz2500IsPhysical)
    {
        uint32_t mbp0 = cpu->_membankPtr[0];
        if ((mbp0 >> 24) != MEMBANK_TYPE_PHYSICAL && (mbp0 >> 24) != MEMBANK_TYPE_PHYSICAL_VRAM)
            mz2500PhysicalReti(cpu);
    }

    // Update INT line with suppression (same window as fetchByte wrapper).
    {
        bool intActive = (((sio_hw_t *) 0xd0000000)->gpio_hi_in & 2) == 0;
        z80_int(&cpu->_Z80, intActive);
    }
}

void MZ2500_dumpTrace(void)
{
    debugf("MZ2500 trace (%d entries, newest last):\r\n", mz2500TraceCount > MZ2500_TRACE_SZ ? MZ2500_TRACE_SZ : mz2500TraceCount);
    int start = mz2500TraceCount > MZ2500_TRACE_SZ ? mz2500TraceHead : 0;
    int count = mz2500TraceCount > MZ2500_TRACE_SZ ? MZ2500_TRACE_SZ : mz2500TraceCount;
    for (int i = 0; i < count; i++)
    {
        int idx = (start + i) % MZ2500_TRACE_SZ;
        char t = (char)mz2500Trace[idx].type;
        uint16_t pc = mz2500Trace[idx].pc;
        switch (t)
        {
        case 'M':
            debugf("  PC=%04X MMU page%d=%02Xh\r\n", pc, mz2500Trace[idx].extra, mz2500Trace[idx].val);
            break;
        case 'P':
            debugf("  PC=%04X PPI port=%02X val=%02X\r\n", pc, mz2500Trace[idx].port, mz2500Trace[idx].val);
            break;
        case 'C':
            debugf("  PC=%04X CRT reg=%02X val=%02X mode=%d\r\n", pc, mz2500Trace[idx].port, mz2500Trace[idx].val, mz2500Trace[idx].extra);
            break;
        case 'O':
            debugf("  PC=%04X PIO A=%02X disp=%d hclg=%d\r\n", pc, mz2500Trace[idx].val, (mz2500Trace[idx].val >> 7) & 1, (mz2500Trace[idx].val >> 6) & 1);
            break;
        case 'B':
            debugf("  PC=%04X %s\r\n", pc, mz2500Trace[idx].val ? "BST (boot)" : "NST (normal)");
            break;
        case 'R':
            debugf("  PC=%04X RESET soft=%d\r\n", pc, mz2500Trace[idx].val);
            break;
        case 'S':
            debugf("  PC=%04X B4h sel page=%d\r\n", pc, mz2500Trace[idx].extra);
            break;
        default:
            debugf("  PC=%04X ?%c port=%02X val=%02X\r\n", pc, t, mz2500Trace[idx].port, mz2500Trace[idx].val);
            break;
        }
    }
    debugf("MMU: ");
    for (int i = 0; i < MZ2500_MMU_PAGES; i++)
        debugf("[%d]=%02Xh ", i, mz2500MmuPage[i]);
    debugf("\r\nboot=%d compat=%d pioA=%02X ppiC=%02X\r\n", mz2500BootMode, mz2500CompatMode, mz2500PioA, mz2500PpiC);
    debugf("IC: enable=%02X vsen=%02X vecTimer=%02X vecVblank=%02X\r\n", mz2500IcEnable, mz2500IcVsen, mz2500IcVecTimer, mz2500IcVecVblank);
    debugf("RETI: count=%lu  INTA: count=%lu lastVec=%02X  delay=%lu\r\n",
           (unsigned long) mz2500RetiCount, (unsigned long) mz2500IntaCount,
           mz2500LastVector, (unsigned long) mz2500IntDelayCount);
    if (mz2500TraceCpu && mz2500TraceCpu->_z80PSRAM)
    {
        debugf("PSRAM: base=%p  RAM[0]=%p  membankPtr[0]=%08lX  membankPtr[16]=%08lX\r\n",
               mz2500TraceCpu->_z80PSRAM,
               &mz2500TraceCpu->_z80PSRAM->RAM[0],
               (unsigned long) mz2500TraceCpu->_membankPtr[0],
               (unsigned long) mz2500TraceCpu->_membankPtr[16]);
    }
    debugf("Blocks ever mapped: ");
    for (int i = 0; i < 64; i++)
        if (mz2500BlockMapped & (1ULL << i))
            debugf("%02Xh ", i);
    debugf("\r\n");
}

// -----------------------------------------------------------------------
// Write-through memio handler: every memory access goes to the physical
// bus AND mirrors to PSRAM at the current MMU-mapped location.
//
// READ:  read from physical bus, store result in PSRAM, return physical value.
// WRITE: write to physical bus, store data in PSRAM. For ROM-mapped pages
//        (BST mode, IPL), writes are redirected to Main RAM bank 0 to
//        match the gate array's write-through behaviour.
// -----------------------------------------------------------------------
uint8_t __func_in_RAM(MZ2500_IO_WT)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint32_t blkIdx   = addr / MEMORY_BLOCK_SIZE;
    uint32_t mbp      = cpu->_membankPtr[blkIdx];
    uint8_t  tp       = (mbp >> 24) & 0xFF;
    uint32_t RAMaddr  = mbp & 0x7FFFFF;
    uint16_t blockaddr = addr & (MEMORY_BLOCK_SIZE - 1);

    if (read)
    {
        uint8_t physByte = Z80CPU_readPhysicalMem(cpu, addr);
        // Mirror to PSRAM at current MMU mapping.
        if (tp == MEMBANK_TYPE_RAM || tp == MEMBANK_TYPE_ROM)
            cpu->_z80PSRAM->RAM[RAMaddr + blockaddr] = physByte;
        return physByte;
    }
    else
    {
        Z80CPU_writePhysicalMem(cpu, addr, data);
        if (tp == MEMBANK_TYPE_ROM)
        {
            // Gate array write-through: writes to ROM-mapped pages go to
            // underlying RAM blocks (00h-03h during BST). These map to
            // PSRAM bank 0 at the same Z80 address.
            cpu->_z80PSRAM->RAM[addr] = data;
        }
        else if (tp == MEMBANK_TYPE_RAM)
        {
            cpu->_z80PSRAM->RAM[RAMaddr + blockaddr] = data;
        }
        return data;
    }
}

// -----------------------------------------------------------------------
// MMU: Map one 8K page to a memory block.
// Updates 16 consecutive _membankPtr[] entries (16 x 512 = 8192 bytes).
// This is the central abstraction — BST/NST and VRAM overlay are all
// expressed as mz2500MapPage() calls.
// -----------------------------------------------------------------------
static void __func_in_RAM(mz2500MapPage)(t_Z80CPU *cpu, uint8_t page, uint8_t block)
{
    int baseIdx = page * MZ2500_MMU_BLOCKS_PER_PAGE;
    uint32_t memType;
    uint32_t psramBank;
    uint32_t psramBase;

    if (block <= MZ2500_MB_MAIN_END)
    {
        // Main RAM 128K: blocks 00h-0Fh.  Two independent 64K banks.
        if (block <= 0x07)
        {
            psramBank = MZ2500_MEMBANK_MAIN0;
            psramBase = (uint32_t)(block - 0x00) * MZ2500_MMU_PAGE_SIZE;
        }
        else
        {
            psramBank = MZ2500_MEMBANK_MAIN1;
            psramBase = (uint32_t)(block - 0x08) * MZ2500_MMU_PAGE_SIZE;
        }
        memType = MEMBANK_TYPE_RAM;
    }
    else if (block >= MZ2500_MB_EXT_START && block <= MZ2500_MB_EXT_END)
    {
        // Extended RAM 128K (MZ-1R26): blocks 10h-1Fh.
        if (block <= 0x17)
        {
            psramBank = MZ2500_MEMBANK_EXT0;
            psramBase = (uint32_t)(block - 0x10) * MZ2500_MMU_PAGE_SIZE;
        }
        else
        {
            psramBank = MZ2500_MEMBANK_EXT1;
            psramBase = (uint32_t)(block - 0x18) * MZ2500_MMU_PAGE_SIZE;
        }
        memType = MEMBANK_TYPE_RAM;
    }
    else if (block >= MZ2500_MB_IPL_START && block <= MZ2500_MB_IPL_END)
    {
        // IPL ROM 32K: blocks 34h-37h.
        psramBank = MZ2500_MEMBANK_IPL;
        psramBase = (uint32_t)(block - MZ2500_MB_IPL_START) * MZ2500_MMU_PAGE_SIZE;
        memType = MEMBANK_TYPE_ROM;
    }
    else if ((block >= MZ2500_MB_GVRAM_START && block <= MZ2500_MB_GVRAM_END) ||
             (block >= MZ2500_MB_GVRAME_START && block <= MZ2500_MB_GVRAME_END) ||
             (block >= MZ2500_MB_RMW_START && block <= MZ2500_MB_RMW_END) ||
              block == MZ2500_MB_TVRAM)
    {
        // All VRAM types: pass through to physical hardware.
        memType = MEMBANK_TYPE_PHYSICAL_VRAM;
        psramBank = 0;
        psramBase = 0;
    }
    else
    {
        // Kanji/PCG (39h), Dictionary (3Ah), Communication ROM (3Ch-3Fh),
        // undefined blocks: pass through to physical.
        memType = MEMBANK_TYPE_PHYSICAL;
        psramBank = 0;
        psramBase = 0;
    }

    for (int i = 0; i < MZ2500_MMU_BLOCKS_PER_PAGE; i++)
    {
        int idx = baseIdx + i;
        if (memType == MEMBANK_TYPE_PHYSICAL_VRAM || memType == MEMBANK_TYPE_PHYSICAL)
        {
            cpu->_membankPtr[idx] = (memType << 24) | (0 << 16) | (idx * MEMORY_BLOCK_SIZE);
        }
        else
        {
            uint32_t offset = psramBase + (i * MEMORY_BLOCK_SIZE);
            cpu->_membankPtr[idx] = (memType << 24) | (psramBank << 16) | offset;
        }
        cpu->_memAttr[psramBank][idx].waitStates = 0;
        cpu->_memAttr[psramBank][idx].tCycSync = (memType == MEMBANK_TYPE_ROM) ? true : false;
    }

    mz2500MmuPage[page] = block;
    if (block < 64)
    {
        if (block >= 0x08 && block <= 0x0F && !(mz2500BlockMapped & (1ULL << block)))
            debugf("MZ2500:1stMAP pg%d→%02Xh PC=%04X\r\n", page, block,
                   mz2500TraceCpu ? Z80_PC(mz2500TraceCpu->_Z80) : 0);
        mz2500BlockMapped |= (1ULL << block);
    }
}

// Remap PSRAM for boot mode (BST): IPL ROM at 0x0000-0x7FFF, RAM at 0x8000-0xFFFF.
// __func_in_RAM: reachable from the E0-E3 PPI I/O handler (BST edge) on Core 1 - keep it out of XIP flash so a Core-0
// flash access can't stall the emulated Z80 mid-remap (see the RP2350 QMI note).
static void __func_in_RAM(mz2500RemapBoot)(t_Z80CPU *cpu)
{
    debugf("MZ2500: Remap -> Boot mode (BST)\r\n");
    mz2500MapPage(cpu, 0, 0x34);   // 0x0000-0x1FFF = IPL ROM
    mz2500MapPage(cpu, 1, 0x35);   // 0x2000-0x3FFF = IPL ROM
    mz2500MapPage(cpu, 2, 0x36);   // 0x4000-0x5FFF = IPL ROM
    mz2500MapPage(cpu, 3, 0x37);   // 0x6000-0x7FFF = IPL ROM
    mz2500MapPage(cpu, 4, 0x04);   // 0x8000-0x9FFF = Main RAM
    mz2500MapPage(cpu, 5, 0x05);   // 0xA000-0xBFFF = Main RAM
    mz2500MapPage(cpu, 6, 0x06);   // 0xC000-0xDFFF = Main RAM
    mz2500MapPage(cpu, 7, 0x07);   // 0xE000-0xFFFF = Main RAM
}

// Remap PSRAM for normal mode (NST): all 8 pages to contiguous RAM blocks 00-07.
// Matches CSP special_reset(): pages 0-7 → blocks 00h-07h (64KB linear).
// __func_in_RAM: reachable from the E0-E3 PPI I/O handler (NST edge) on Core 1 - see mz2500RemapBoot.
static void __func_in_RAM(mz2500RemapNormal)(t_Z80CPU *cpu)
{
    debugf("MZ2500: Remap -> Normal mode (NST)\r\n");
    mz2500MapPage(cpu, 0, 0x00);
    mz2500MapPage(cpu, 1, 0x01);
    mz2500MapPage(cpu, 2, 0x02);
    mz2500MapPage(cpu, 3, 0x03);
    mz2500MapPage(cpu, 4, 0x04);
    mz2500MapPage(cpu, 5, 0x05);
    mz2500MapPage(cpu, 6, 0x06);
    mz2500MapPage(cpu, 7, 0x07);
}

// Method to write out a file data buffer into the internal emulation RAM.
void MZ2500_readFileData(void *ctx, void *cfg, int filepos, char *buf, int len)
{
    t_Z80CPU *cpu = (t_Z80CPU *) ctx;
    t_drvROMConfig *config = (t_drvROMConfig *) cfg;
    if (cpu == NULL || config == NULL) return;

    for (uint32_t fileIdx = 0; fileIdx < len; fileIdx++)
    {
        for (int loadIdx = 0; loadIdx < config->romAddrCount; loadIdx++)
        {
            int baseWindowAddr = (filepos - config->romAddr[loadIdx].position) + fileIdx;
            if (baseWindowAddr >= 0 && baseWindowAddr < config->romAddr[loadIdx].size)
            {
                uint32_t targetAddr =
                    (uint32_t)(config->romAddr[loadIdx].bank * MEMORY_PAGE_SIZE) + (uint32_t)config->romAddr[loadIdx].addr + (uint32_t)baseWindowAddr;
                cpu->_z80PSRAM->RAM[targetAddr] = buf[fileIdx];
            }
        }
    }
}

// Method to write out a stored ROM into the internal emulation RAM.
void MZ2500_readROMData(void *ctx, void *cfg, char *buf, int len)
{
    t_Z80CPU *cpu = (t_Z80CPU *) ctx;
    t_drvROMConfig *config = (t_drvROMConfig *) cfg;
    if (cpu == NULL || config == NULL) return;

    for (int loadIdx = 0; loadIdx < config->romAddrCount; loadIdx++)
    {
        uint32_t srcAddr = config->romAddr[loadIdx].position;
        uint32_t dstAddr = (uint32_t)(config->romAddr[loadIdx].bank * MEMORY_PAGE_SIZE) + (uint32_t)config->romAddr[loadIdx].addr;
        uint32_t size = (config->romAddr[loadIdx].size > len ? len : config->romAddr[loadIdx].size);
        size = (size > MEMORY_SIZE ? MEMORY_SIZE : size);
        if (config->romAddr[loadIdx].position > len) continue;

        for (uint32_t idx = 0; idx < size; idx++)
            cpu->_z80PSRAM->RAM[dstAddr + idx] = buf[srcAddr + idx];

        if (config->romAddr[loadIdx].bank == 0)
        {
            for (int idx = config->romAddr[loadIdx].addr / MEMORY_BLOCK_SIZE;
                 idx < (config->romAddr[loadIdx].addr + config->romAddr[loadIdx].size) / MEMORY_BLOCK_SIZE;
                 idx++)
            {
                cpu->_membankPtr[idx] = (MEMBANK_TYPE_RAM << 24) | (idx * MEMORY_BLOCK_SIZE);
                cpu->_memAttr[MZ2500_MEMBANK_MAIN0][idx].waitStates = config->romAddr[loadIdx].wait;
                cpu->_memAttr[MZ2500_MEMBANK_MAIN0][idx].tCycSync = config->romAddr[loadIdx].sync == 0 ? false : true;
            }
        }
        debugf("ROM_LOAD: file=%s bank=%d addr=%04x size=%d first=%02x\r\n",
               config->romFile, config->romAddr[loadIdx].bank,
               config->romAddr[loadIdx].addr, size, buf[srcAddr]);
    }
}

// -----------------------------------------------------------------------
// MMU I/O handler (ports B4h-B5h).
// B4h: page select register (bits 2:0 = page 0-7, auto-increments after B5h).
// B5h: memory block assignment (bits 5:0 = block number 00h-3Fh).
// -----------------------------------------------------------------------
uint8_t __func_in_RAM(MZ2500_IO_MMU)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t port = addr & 0xFF;

    if (read)
    {
        // Read from physical gate array — its auto-increment state is
        // authoritative. Sync our shadow from the returned value so that
        // subsequent shadow lookups remain correct.
        uint8_t val = Z80CPU_readPhysicalIO(cpu, addr);
        if (port == 0xB5)
        {
            uint8_t page = mz2500MmuSelectReg & 0x07;
            mz2500MmuPage[page] = val & 0x3F;
            mz2500MmuSelectReg = (mz2500MmuSelectReg & ~0x07) | ((page + 1) & 0x07);
        }
        return val;
    }

    if (port == 0xB4)
    {
        mz2500MmuSelectReg = data;
        mz2500Log('S', port, data, data & 0x07);  // Log page select for auto-increment tracking.
    }
    else if (port == 0xB5)
    {
        uint8_t page = mz2500MmuSelectReg & 0x07;
        uint8_t block = data & 0x3F;
        mz2500Log('M', port, block, page);
        mz2500MapPage(cpu, page, block);
        // Auto-increment the page select register.
        mz2500MmuSelectReg = (mz2500MmuSelectReg & ~0x07) | ((page + 1) & 0x07);
    }

    // Pass through to physical hardware so the real gate array stays in sync.
    Z80CPU_writePhysicalIO(cpu, addr, data);
    return 0;
}

// -----------------------------------------------------------------------
// 8255 PPI I/O handler (ports E0h-E3h).
// Intercepts writes to track BST/NST memory mode transitions.
//
// MZ-2500 Port C bit assignments:
//   PC7: Tape write data
//   PC6: REC2 (recording/playback)
//   PC5: KINH (disable REW/FF/STOP buttons)
//   PC4: OPEN (eject cassette)
//   PC3: BST (start boot state, L active)
//   PC2: SOUND (beep output)
//   PC1: NST (start normal state, H active)
//   PC0: VGATE (screen display: 0=display, 1=blank)
// -----------------------------------------------------------------------
uint8_t __func_in_RAM(MZ2500_IO_PPI)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t port = addr & 0x03;

    // Reads pass through to the physical PPI, then the CMT overlays its virtual cassette inputs (Port B / E1: RDATA,
    // tape-present, write-enable, TEND run-sense) in Virtual mode; every other port is returned unchanged.
    if (read)
        return CMT_ControlledIO(cpu, true, addr, Z80CPU_readPhysicalIO(cpu, addr));

    // In VIRTUAL mode, snoop Port C for the BST/NST memory-mode transitions and remap the emulated memory. In PHYSICAL
    // mode the real MZ-2500 gate array performs the remap itself, so skip all of this and only intercept the cassette
    // bits below - this is what lets a virtual CMT attach to a physically-hosted MZ-2500.
    if (!mz2500IsPhysical)
    {
    if (port == 2)
    {
        uint8_t oldPpiC = mz2500PpiC;
        mz2500PpiC = data;

        mz2500Log('P', 0xE2, data, 0);
        // Detect NST rising edge (C1: 0->1).
        // The gate array switches memory banks on NST, but only after it
        // sees /RESET → M1 fetch from 0x0000. In virtual mode we must
        // generate this sequence on the physical bus to trigger the switch,
        // then read back the gate array's MMU state and apply it.
        if ((data & 0x02) && !(oldPpiC & 0x02) && mz2500BootMode)
        {
            mz2500Log('B', 0, 0, 0);  // NST
            mz2500BootMode = false;
            // NST special_reset: remap ALL 8 pages to contiguous RAM 00h-07h.
            // The IPL ROM has already used the MMU to copy data to RAM blocks
            // 00h-03h before triggering NST. CSP confirms writes to ROM are
            // discarded (no write-through) — the IPL remaps pages via B4h/B5h.
            if (!mz2500IsPhysical)
            {
                mz2500MapPage(cpu, 0, 0x00);
                mz2500MapPage(cpu, 1, 0x01);
                mz2500MapPage(cpu, 2, 0x02);
                mz2500MapPage(cpu, 3, 0x03);
                mz2500MapPage(cpu, 4, 0x04);
                mz2500MapPage(cpu, 5, 0x05);
                mz2500MapPage(cpu, 6, 0x06);
                mz2500MapPage(cpu, 7, 0x07);
            }
            Z80CPU_writePhysicalIO(cpu, addr, data);
            mz2500SoftReset = true;
            cpu->forceReset = true;
            return 0;
        }
        // Detect BST falling edge (C3: 1->0).
        if (!(data & 0x08) && (oldPpiC & 0x08))
        {
            mz2500Log('B', 0, 1, 0);  // BST
            mz2500BootMode = true;

            mz2500RemapBoot(cpu);
            Z80CPU_writePhysicalIO(cpu, addr, data);
            mz2500SoftReset = true;
            cpu->forceReset = true;
            return 0;
        }
    }
    else if (port == 3)
    {
        if ((data & 0x80) == 0)
        {
            // Bit set/reset command.
            uint8_t bitNum = (data >> 1) & 0x07;
            bool bitSet = (data & 0x01) != 0;
            uint8_t oldPpiC = mz2500PpiC;

            if (bitSet)
                mz2500PpiC |= (1 << bitNum);
            else
                mz2500PpiC &= ~(1 << bitNum);

            if (bitNum == 1 && bitSet && !(oldPpiC & 0x02) && mz2500BootMode)
            {
                mz2500BootMode = false;
                if (!mz2500IsPhysical)
                {
                    mz2500MapPage(cpu, 0, 0x00);
                    mz2500MapPage(cpu, 1, 0x01);
                    mz2500MapPage(cpu, 2, 0x02);
                    mz2500MapPage(cpu, 3, 0x03);
                    mz2500MapPage(cpu, 4, 0x04);
                    mz2500MapPage(cpu, 5, 0x05);
                    mz2500MapPage(cpu, 6, 0x06);
                    mz2500MapPage(cpu, 7, 0x07);
                }
                Z80CPU_writePhysicalIO(cpu, addr, data);
                mz2500SoftReset = true;
                cpu->forceReset = true;
                return 0;
            }
            if (bitNum == 3 && !bitSet && (oldPpiC & 0x08))
            {
                mz2500BootMode = true;
                mz2500RemapBoot(cpu);
                Z80CPU_writePhysicalIO(cpu, addr, data);
                mz2500SoftReset = true;
                cpu->forceReset = true;
                return 0;
            }
        }
        else
        {
            mz2500PpiC = 0;
        }
    }
    }  // end !mz2500IsPhysical (in physical mode the real gate array handles BST/NST)

    // Delegate the cassette bits (Port A transport commands, Port C WDATA / head R-W / eject) to the CMT. In PHYSICAL
    // mode this is the ONLY interception here; in VIRTUAL mode it runs for writes that did NOT trigger an NST/BST remap
    // above (those early-return), so the CMT never sees the PC1(NST)/PC3(BST) memory-mode bits.
    CMT_ControlledIO(cpu, false, addr, data);

    // When a virtual CMT is active, hold the REAL cassette transport idle so it can't drive (and possibly erase) a tape
    // physically in the deck. Suppress only the cassette bits; the non-cassette bits still reach the hardware (Port A
    // PA4=VID screen-invert + PA5-7 APSS; Port C display/sound/NST/BST PC0-3).
    uint8_t phys = data;
    if (CMT_ControlledVirtualActive())
    {
        if (port == 0)
            phys = data | 0x0F;  // MZ-2500 Port A PA0-3 transport is ACTIVE-LOW: idle = HIGH; keep VID/APSS upper bits.
        else if (port == 2)
            phys = (uint8_t) ((data & 0x0F) | 0x50);  // PC4=no-eject, PC6=play(not record); WDATA/KINH held low.
        else if (port == 3 && (data & 0x80) == 0 && (((data >> 1) & 0x07) >= 4))
            return 0;  // suppress BSR write to a cassette Port C bit (PC4-7).
    }

    Z80CPU_writePhysicalIO(cpu, addr, phys);
    return 0;
}

// -----------------------------------------------------------------------
// Z80 PIO Port A I/O handler (port E8h).
// Intercepts writes to track compatibility mode VRAM paging.
//
// MZ-2500 PIO Port A bit assignments:
//   A7: DISP (compat mode: 0=main RAM, 1=VRAM at D000-FFFF)
//   A6: HCLG (compat mode: 0=graphic VRAM, 1=text VRAM)
//   A5: CH80 (0=40 column, 1=80 column)
//   A4: STB4 (key strobe control)
//   A3-A0: STB3-STB0 (key strobe column select)
// -----------------------------------------------------------------------
uint8_t __func_in_RAM(MZ2500_IO_PIO)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (read)
        return Z80CPU_readPhysicalIO(cpu, addr);

    bool newDisp = (data & 0x80) != 0;
    bool newHclg = (data & 0x40) != 0;
    mz2500Log('O', 0xE8, data, 0);

    // In compatibility mode, DISP/HCLG control VRAM paging via MMU.
    if (mz2500CompatMode == MZ2500_MODE_MZ2000 || mz2500CompatMode == MZ2500_MODE_MZ80B)
    {
        if (newDisp != mz2500VramDisp || newHclg != mz2500VramHclg)
        {
            mz2500VramDisp = newDisp;
            mz2500VramHclg = newHclg;

            if (mz2500CompatMode == MZ2500_MODE_MZ2000)
            {
                // MZ-2000 mode: DISP=1 overlays VRAM at D000-FFFF.
                // HCLG=1 means character VRAM at D000-D7FF (text VRAM block).
                // HCLG=0 means graphics VRAM at C000-FFFF.
                if (newDisp)
                {
                    if (newHclg)
                    {
                        mz2500MapPage(cpu, 6, MZ2500_MB_TVRAM);    // C000-DFFF = Text VRAM
                    }
                    else
                    {
                        mz2500MapPage(cpu, 6, MZ2500_MB_GVRAM_START);      // C000-DFFF = GVRAM Blue
                        mz2500MapPage(cpu, 7, MZ2500_MB_GVRAM_START + 1);  // E000-FFFF = GVRAM Blue+
                    }
                }
                else
                {
                    // VRAM disabled — restore saved RAM pages.
                    mz2500MapPage(cpu, 6, mz2500CompatSavedPages[6]);
                    mz2500MapPage(cpu, 7, mz2500CompatSavedPages[7]);
                }
            }
            else if (mz2500CompatMode == MZ2500_MODE_MZ80B)
            {
                // MZ-80B mode: A7 = VRAM at D000-FFFF, A6 = VRAM at 5000-7FFF.
                if (newDisp)
                {
                    mz2500MapPage(cpu, 6, MZ2500_MB_TVRAM);                // D000-DFFF = Text VRAM
                    mz2500MapPage(cpu, 7, MZ2500_MB_GVRAM_START);          // E000-FFFF = GVRAM
                }
                else
                {
                    mz2500MapPage(cpu, 6, mz2500CompatSavedPages[6]);
                    mz2500MapPage(cpu, 7, mz2500CompatSavedPages[7]);
                }

                if (newHclg)
                {
                    mz2500MapPage(cpu, 2, MZ2500_MB_TVRAM);                // 5000-5FFF = Text VRAM
                    mz2500MapPage(cpu, 3, MZ2500_MB_GVRAM_START);          // 6000-7FFF = GVRAM
                }
                else
                {
                    mz2500MapPage(cpu, 2, mz2500CompatSavedPages[2]);
                    mz2500MapPage(cpu, 3, mz2500CompatSavedPages[3]);
                }
            }
        }
    }

    mz2500PioA = data;
    Z80CPU_writePhysicalIO(cpu, addr, data);
    return 0;
}

// -----------------------------------------------------------------------
// CRT controller I/O handler (ports F4h-F7h).
// Passes all I/O through to physical hardware but intercepts writes to
// CRT register 0Fh to track compatibility mode changes.
//
// CRT register 0Fh:
//   Bit 3 (200): 0=24kHz/400 rasters, 1=15kHz/200 rasters
//   Bits 1:0 (MOD): 00=MZ-2500, 01=MZ-2000, 10=MZ-80B, 11=fixed MZ-2500
// -----------------------------------------------------------------------
uint8_t __func_in_RAM(MZ2500_IO_CRT)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t port = addr & 0xFF;

    if (read)
        return Z80CPU_readPhysicalIO(cpu, addr);

    if (port == 0xF4)
    {
        mz2500CrtRegAddr = data;
    }
    else if (port == 0xF5)
    {
        if (mz2500CrtRegAddr == 0x0F)
        {
            uint8_t newMode = data & 0x03;
            if (newMode != mz2500CompatMode)
            {
                mz2500Log('C', 0x0F, data, newMode);
                mz2500CompatMode = newMode;
                // Save current MMU pages for VRAM overlay restore.
                if (newMode == MZ2500_MODE_MZ2000 || newMode == MZ2500_MODE_MZ80B)
                {
                    memcpy(mz2500CompatSavedPages, mz2500MmuPage, sizeof(mz2500CompatSavedPages));
                    mz2500VramDisp = false;
                    mz2500VramHclg = false;
                }
            }
        }
    }

    Z80CPU_writePhysicalIO(cpu, addr, data);
    return 0;
}

// 8253 PIT handler (E4h-E7h, F0h-F3h): pass through to physical hardware.
uint8_t __func_in_RAM(MZ2500_IO_PIT)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (read)
        return Z80CPU_readPhysicalIO(cpu, addr);

    Z80CPU_writePhysicalIO(cpu, addr, data);
    return 0;
}

// Interrupt controller handler (C6h-C7h): log + pass through.
uint8_t __func_in_RAM(MZ2500_IO_IntCtrl)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t port = addr & 0xFF;
    if (read)
        return Z80CPU_readPhysicalIO(cpu, addr);

    if (port == 0xC6)
    {
        mz2500Log('I', port, data, 0);
        mz2500IcVsen = (data >> 4) & 0x0F;
        mz2500IcEnable = data & 0x0F;

        // CSP analysis confirms: IPL ROM is write-protected (writes discarded,
        // no write-through to RAM). The IPL uses the MMU to remap pages and
        // explicitly copies data to RAM blocks. PSRAM has correct data from
        // virtual mode execution — do NOT sync from physical RAM (it doesn't
        // have game code, only stale IPL copy).
    }
    else if (port == 0xC7)
    {
        mz2500Log('I', port, data, 0);
        if (mz2500IcVsen & 0x08) mz2500IcVecVblank = data;
        if (mz2500IcVsen & 0x04) mz2500IcVecTimer = data;
    }

    Z80CPU_writePhysicalIO(cpu, addr, data);
    return 0;
}

// OPN handler (C8h-C9h): log timer-related register writes + pass through.
static uint8_t mz2500OpnRegAddr = 0;
uint8_t __func_in_RAM(MZ2500_IO_OPN)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t port = addr & 0xFF;
    if (read)
        return Z80CPU_readPhysicalIO(cpu, addr);

    if (port == 0xC8)
    {
        mz2500OpnRegAddr = data;
    }
    else if (port == 0xC9)
    {
        // Log timer-related registers silently (no debugf — timing-sensitive).
        if (mz2500OpnRegAddr >= 0x24 && mz2500OpnRegAddr <= 0x27)
        {
            mz2500Log('T', mz2500OpnRegAddr, data, 0);
        }
    }

    Z80CPU_writePhysicalIO(cpu, addr, data);
    return 0;
}

// Debug handler.
uint8_t __func_in_RAM(MZ2500_IO_Debug)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void)(addr);
    if (read)
        return (0xFF);
    debug_putchar(data);
    return (0);
}

// Reset handler.
uint8_t MZ2500_Reset(t_Z80CPU *cpu)
{
    uint8_t result = mz2500IsPhysical ? 0 : 1;
    mz2500IntDelayCount = 0;  // Reset one-shot INT suppression for new boot sequence.
    mz2500RetiCount  = 0;
    mz2500IntaCount  = 0;
    mz2500LastVector = 0xFF;
    mz2500BlockMapped = 0;

    // Virtual mode: clear stale INT state — int_line survives z80_instant_reset
    // and can cause premature interrupts if it was left active from a previous boot.
    if (!mz2500IsPhysical)
        z80_int(&cpu->_Z80, false);

    if (!mz2500IsPhysical)
    {
        if (mz2500SoftReset)
        {
            mz2500SoftReset = false;
            // Read physical bus at key addresses to see gate array's actual mapping.
            if (!mz2500BootMode)
            {
                uint8_t p0 = Z80CPU_readPhysicalMem(cpu, 0x0000);
                uint8_t p1 = Z80CPU_readPhysicalMem(cpu, 0x0001);
                uint8_t vl = Z80CPU_readPhysicalMem(cpu, 0x02FC);
                uint8_t vh = Z80CPU_readPhysicalMem(cpu, 0x02FD);
                debugf("MZ2500_Reset: NST phys@0000=%02X%02X @02FC=%02X%02X(ISR=%04X)\r\n",
                       p0, p1, vl, vh, ((uint16_t)vh << 8) | vl);
            }
            debugf("MZ2500_Reset: software -> %s\r\n", mz2500BootMode ? "BST" : "NST");
        }
        else
        {
            // Physical reset — detect mode from ROM signature.
            bool romDetected = false;
            uint8_t b0 = 0, b1 = 0;
            for (int retry = 0; retry < 10; retry++)
            {
                if (retry > 0) sleep_ms(5);
                b0 = Z80CPU_readPhysicalMem(cpu, 0x0000);
                b1 = Z80CPU_readPhysicalMem(cpu, 0x0001);
                if ((b0 != 0x00 || b1 != 0x00) && (b0 != 0xFF || b1 != 0xFF))
                {
                    romDetected = true;
                    break;
                }
            }
            mz2500BootMode = romDetected;
            debugf("MZ2500_Reset: physical, %s at 0000 (%02X %02X)\r\n",
                   romDetected ? "ROM" : "RAM", b0, b1);
        }

        if (mz2500BootMode)
        {
            mz2500PpiC = 0;
            mz2500PioA = 0;
            mz2500CompatMode = MZ2500_MODE_NATIVE;
            mz2500CrtRegAddr = 0;
            mz2500VramDisp = false;
            mz2500VramHclg = false;
            mz2500MmuSelectReg = 0;
            // Re-mirror IPL ROM now that physical hardware is confirmed ready.
            // The Init-time mirror may have copied zeros if hardware wasn't in
            // BST mode yet.
            if (!mz2500IsPhysical)
                Z80CPU_taskMirrorPhysicalToInternalRAM(cpu, (MZ2500_MEMBANK_IPL << 16) | 0x0000, 0x0000, 0x8000);
            mz2500RemapBoot(cpu);
        }
        else
        {
            // NST: preserve MMU state — the IPL or software has already
            // programmed the correct mapping before triggering NST.
            debugf("MZ2500: Remap -> Normal mode (NST, MMU preserved)\r\n");
        }
    }

    for (size_t i = 0; i < interfaceFuncMapSize; i++)
    {
        if (interfaceFuncMap[i].active)
            result |= interfaceFuncMap[i].resetFuncPtr(cpu);
    }

    return (result);
}

// Poll Callback handler.
uint8_t __func_in_RAM(MZ2500_PollCB)(t_Z80CPU *cpu)
{
    uint8_t result = 0;
    for (size_t i = 0; i < interfaceFuncMapSize; i++)
    {
        if (interfaceFuncMap[i].active)
            result |= interfaceFuncMap[i].pollFuncPtr(cpu);
    }
    return (result);
}

// Task processing handler.
uint8_t MZ2500_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
{
    uint8_t result = 0;
    for (size_t i = 0; i < interfaceFuncMapSize; i++)
    {
        if (interfaceFuncMap[i].active)
            result |= interfaceFuncMap[i].taskFuncPtr(cpu, task, param);
    }
    return (result);
}

// -----------------------------------------------------------------------
// Driver initialisation.
//
// MZ-2500 Memory Architecture:
//   8 x 8K pages (64K address space) independently mapped via ports B4h/B5h.
//   Boot (BST): Pages 0-3 = IPL ROM (34h-37h), Pages 4-7 = Main RAM.
//   Normal (NST): All pages = Main RAM (software-controlled banking).
//   VRAM, Kanji ROM, PCG, etc. accessed by remapping pages via the MMU.
//
// MZ-2500 I/O:
//   All peripherals in I/O port space. No memory-mapped I/O.
//   Graphics controller, palette, CRT, OPN, interrupt controller, RTC,
//   joystick, printer all pass through to physical hardware.
// -----------------------------------------------------------------------
uint8_t MZ2500_Init(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, t_drvConfig *config, const char *ifName)
{
    uint8_t result = 0;

    // Store appConfig in CPU struct so interface drivers (e.g. MZ1E30) can access flash ROMs.
    cpu->appConfig = appConfig;

    // Interface name validation call.
    if (ifName != NULL && config == NULL)
    {
        for (size_t i = 0; i < interfaceFuncMapSize; i++)
        {
            const char *constant = interfaceFuncMap[i].interfaceFuncName;
            size_t constantLen = strlen(constant);
            if (strncasecmp(ifName, constant, constantLen) == 0 && strlen(ifName) == constantLen)
                result = 1;
        }
    }
    else if (ifName == NULL && config != NULL)
    {
        bool isPhysical = config->isPhysical;

        // Write-through mode: physical bus cycles for all memory access
        // but mirror reads/writes to PSRAM via MMU-tracked mapping.
        // Treat as virtual for code paths (MMU/PPI/IO tracking active).
        if (isPhysical && mz2500WriteThrough)
        {
            debugf("MZ2500_Init: *** WRITE-THROUGH MODE ***\r\n");
            mz2500IsPhysical = false;  // Virtual code paths active.
        }
        else
        {
            mz2500IsPhysical = isPhysical;
            mz2500WriteThrough = false;  // Only active in physical mode.
        }

        // Initialise state.
        mz2500BootMode      = true;
        mz2500PpiC         = 0;
        mz2500PioA         = 0;
        mz2500IntDelayCount = 0;
        mz2500RetiCount     = 0;
        mz2500IntaCount     = 0;
        mz2500LastVector    = 0xFF;
        mz2500BlockMapped   = 0;
        mz2500CompatMode    = MZ2500_MODE_NATIVE;
        mz2500CrtRegAddr    = 0;
        mz2500VramDisp      = false;
        mz2500VramHclg      = false;
        mz2500PhysMemSynced = false;
        mz2500MmuSelectReg  = 0;
        memset(mz2500MmuPage, 0, sizeof(mz2500MmuPage));
        memset(mz2500CompatSavedPages, 0, sizeof(mz2500CompatSavedPages));

        // Initial memory map: all PHYSICAL (overridden below for virtual/write-through mode).
        for (int idx = 0; idx < MEMORY_PAGE_BLOCKS; idx++)
        {
            cpu->_membankPtr[idx] = (MEMBANK_TYPE_PHYSICAL << 24) | (0 << 16) | (idx * MEMORY_BLOCK_SIZE);
            cpu->_memAttr[0][idx].waitStates = 0;
            cpu->_memAttr[0][idx].tCycSync = false;
            cpu->_z80PSRAM->memPtr[idx] = 0x00000000;
        }

        // Clear memory-mapped I/O (none on MZ-2500).
        for (int idx = 0; idx < MEMORY_PAGE_SIZE; idx++)
            cpu->_z80PSRAM->memioPtr[idx] = (t_MemoryFunc) NULL;
        memset(cpu->memioMap, 0, MEMIO_BITMAP_SIZE);

        // If virtual or write-through, set up boot mode via MMU.
        if (!mz2500IsPhysical)
            mz2500RemapBoot(cpu);

        // Write-through: install memio handler on all 64K addresses.
        // For RAM/ROM-typed blocks the hot loop calls this handler;
        // for PHYSICAL-typed blocks (VRAM etc.) the hot loop skips it.
        if (mz2500WriteThrough)
        {
            for (int idx = 0; idx < MEMORY_PAGE_SIZE; idx++)
                cpu->_z80PSRAM->memioPtr[idx] = (t_MemoryFunc) MZ2500_IO_WT;
            memset(cpu->memioMap, 0xFF, MEMIO_BITMAP_SIZE);
        }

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

        // Setup I/O port handlers (virtual + write-through modes).
        for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
        {
            t_MemoryFunc ioPtr = (t_MemoryFunc) NULL;
            if (!mz2500IsPhysical)
            {
                uint8_t port = idx & 0xFF;

                // MMU (B4h-B5h): intercept memory banking.
                if (port == 0xB4 || port == 0xB5)
                    ioPtr = (t_MemoryFunc) MZ2500_IO_MMU;

                // 8255 PPI (E0h-E3h) is hooked below (outside this VIRTUAL-only block) so it can also install in
                // PHYSICAL mode when a virtual CMT is present.

                // Z80 PIO Port A (E8h): intercept compat VRAM paging.
                if (port == 0xE8)
                    ioPtr = (t_MemoryFunc) MZ2500_IO_PIO;

                // CRT controller (F4h-F5h): intercept compat mode register.
                if (port == 0xF4 || port == 0xF5)
                    ioPtr = (t_MemoryFunc) MZ2500_IO_CRT;

                // 8253 PIT (E4h-E7h): log timer programming + pass through.
                if (port >= 0xE4 && port <= 0xE7)
                    ioPtr = (t_MemoryFunc) MZ2500_IO_PIT;

                // 8253 GATE (F0h-F3h): log gate pulses + pass through.
                if (port >= 0xF0 && port <= 0xF3)
                    ioPtr = (t_MemoryFunc) MZ2500_IO_PIT;

                // Interrupt controller (C6h-C7h): track state + pass through.
                if (port == 0xC6 || port == 0xC7)
                    ioPtr = (t_MemoryFunc) MZ2500_IO_IntCtrl;

                // OPN (C8h-C9h): track timer registers + pass through.
                if (port == 0xC8 || port == 0xC9)
                    ioPtr = (t_MemoryFunc) MZ2500_IO_OPN;
            }
            // 8255 PPI (E0h-E3h): in VIRTUAL mode always hooked (drives the emulated BST/NST memory remap). In PHYSICAL
            // mode the real gate array performs BST/NST and drives the real cassette, so the handler is installed ONLY
            // when a virtual CMT is present - to intercept/overlay the cassette bits and hold the real deck idle. Without
            // a CMT, PHYSICAL mode leaves E0-E3 unhooked (native timing). The handler is physical-aware (skips BST/NST).
            if (((idx & 0xFF) >= 0xE0 && (idx & 0xFF) <= 0xE3) && (!mz2500IsPhysical || cmtEnabled))
                ioPtr = (t_MemoryFunc) MZ2500_IO_PPI;

            // Debug output (both modes).
            if ((idx & 0xFF) == 0x50) ioPtr = (t_MemoryFunc) MZ2500_IO_Debug;
            cpu->_z80PSRAM->ioPtr[idx] = ioPtr;
        }


        // Copy IPL ROM from physical to PSRAM (32K).
        if (!mz2500IsPhysical)
        {
            Z80CPU_taskMirrorPhysicalToInternalRAM(cpu, (MZ2500_MEMBANK_IPL << 16) | 0x0000, 0x0000, 0x8000);
        }

        // Install handlers.
        config->resetPtr = MZ2500_Reset;
        config->pollPtr  = MZ2500_PollCB;
        config->taskPtr  = MZ2500_TaskProcessor;
        mz2500TraceCpu = cpu;  // Save for trace PC capture.

        // Register debug shell hooks for this machine.
#ifdef INCLUDE_DBGSH
        cpu->dbgHooks.machineName      = "MZ-2500";
        cpu->dbgHooks.machineTraceName = "MMU/IO";
        cpu->dbgHooks.machineTraceDump = MZ2500_dumpTrace;
#endif

        // Virtual mode: override Z80 library callbacks with MZ-2500 versions.
        // Physical mode must run as a vanilla Z80 — no modifications.
        if (!mz2500IsPhysical)
        {
            // RETI: generate physical ED 4D bus sequence for gate array in_service.
            cpu->_Z80.reti  = MZ2500_retiHandler;
            // fetchByte: wrapper that suppresses premature interrupts during init.
            cpu->_Z80.fetch = MZ2500_fetchByte;
            // INTA: generate physical RETI after every interrupt acknowledge to
            // clear IC in_service (ISRs may use RET instead of RETI).
            cpu->_Z80.inta  = MZ2500_readIntAck;
        }

        // Set machine type for shared interfaces (MZ8BFI uses this for FDC geometry).
        MZ8BFI_machineType = MZ_2500;

        // The MZ-2500 cassette is I/O-commanded: request the controlled CMT family so CMT_Init installs no memory hook,
        // and the MZ-2500 transport dialect - like the MZ-2000 (active-low PA0-3 = REW/FF/PLAY/STOP, PB6/PB5/PB4) but
        // also reporting PB3 TEND run-sense. The driver's PPI handler delegates the cassette bits to CMT_ControlledIO.
        CMT_requestedFamily = CMT_FAMILY_CONTROLLED;
        CMT_requestedCtrlVariant = CMT_CV_MZ2500;

        // Configure interfaces.
        for (int ifIdx = 0; ifIdx < config->ifCount; ifIdx++)
        {
            bool ifPhysical = config->ifConfig[ifIdx].isPhysical;
            (void)ifPhysical;

            for (int romIdx = 0; romIdx < config->ifConfig[ifIdx].romCount; romIdx++)
            {
                if (Z80CPU_ReadROM(appConfig,
                                   config->ifConfig[ifIdx].romConfig[romIdx].romFile,
                                   cpu,
                                   &config->ifConfig[ifIdx].romConfig[romIdx],
                                   MZ2500_readROMData,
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
                if (strncasecmp(config->ifConfig[ifIdx].name, constant, constantLen) == 0 && strlen(config->ifConfig[ifIdx].name) == constantLen)
                {
                    if (interfaceFuncMap[i].initFuncPtr(cpu, (t_drvIFConfig *) &config->ifConfig[ifIdx]) != 0)
                        interfaceFuncMap[i].active = true;
                }
            }
        }

        // Enable physical M1 bus cycles. In physical mode this provides DRAM refresh.
        // In virtual mode the MZ-2500 gate array needs M1 cycles to advance its
        // internal clocks (8253 timer, interrupt controller) — without them /INT
        // is never asserted and interrupts don't fire.
        cpu->refreshEnable = true;

        // Debug dump.
        debugf("MZ2500_Init: mode=%s MMU pages:", mz2500WriteThrough ? "WRITE-THROUGH" : (mz2500IsPhysical ? "PHYSICAL" : "VIRTUAL"));
        for (int p = 0; p < MZ2500_MMU_PAGES; p++)
            debugf(" [%d]=%02Xh", p, mz2500MmuPage[p]);
        debugf("\r\n");
    }

    return (result);
}

//---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------
