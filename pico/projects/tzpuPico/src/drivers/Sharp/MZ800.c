/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ800.c
// Created:         Jun 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Sharp MZ-800
//                  Host driver for the Sharp MZ-800, successor to the MZ-700/MZ-1500. The MZ-800 has
//                  two runtime modes selected by the GDG Display-Mode register (DMD, port 0xCE bit 3):
//                    - MZ-700 mode : memory-mapped I/O at 0xE000, text/attribute VRAM at 0xD000, and
//                    - MZ-800 mode : native GDG graphics (320x200 / 640x200, palette), a different
//                                    memory-bank scheme and port-mapped I/O at 0xCC-0xD7.
//                  A single instance of this driver handles both sub-modes. It owns the emulated memory
//                  map (bank switching via ports 0xE0-0xE6) and serves the unbanked DRAM from fast
//                  internal RAM, while leaving the video (GDG VRAM), sound (PSG), keyboard and the
//                  floppy/QD controllers on the physical MZ-800 hardware. Banking writes are mirrored to
//                  the physical mapper so the real machine's VRAM/ROM/IO windows track the emulation.
//
//                  The MZ-800 memory-bank and GDG semantics are ported from the reference mz800emu
//                  source bundled at SharpSoft/MZ-800/EMU/Linux/src/{port.c, memory/memory.c, gdg/}.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Jun 2026 v1.0 - Initial write, modelled on MZ700.c / MZ1500.c.
//                  Aug 2026      - TZFS floppy-boot support (TZFS v1.8.3). Added cgWindow tracking so an MZ-800-mode
//                                  OS that loads a PCG font (IN 0xE0) reaches the real CG-ROM/CG-RAM under TZFS
//                                  (fixes disk-BASIC garbled text) while leaving native games such as Flappy
//                                  unaffected. Added a reset restore that, after a floppy-booted OS, re-loads the
//                                  pristine block-0 monitor + TZFS UROM (which the OS clobbered while it ran in
//                                  TZMM_DSKRUN, since block-0 ROM/RAM alias the same PSRAM) and forces a TZFS
//                                  cold-boot, so the reset switch returns to TZFS rather than the bare 1Z-013A
//                                  monitor. See MZ800_restoreTZFSRoms and MZ800_Reset.
//
// Notes:           See Makefile to enable/disable conditional components.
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
#include "drivers/Sharp/MZ-1E19.h"
#include "drivers/Sharp/MZ-1R12.h"
#include "drivers/Sharp/MZ-1R18.h"
#include "drivers/Sharp/MZ-1R23.h"
#include "drivers/Sharp/MZ-1R37.h"
#include "drivers/Sharp/MZ80FIO.h"
#include "drivers/Sharp/MZ80AFI.h"
#include "drivers/Sharp/MZ8BFI.h"
#include "drivers/Sharp/MZ1E30.h"
#include "drivers/Sharp/PIO-3034.h"
#include "drivers/Sharp/Celestite.h"
#include "drivers/Sharp/MZ8BIO3.h"
#include "drivers/Sharp/MZ1E24.h"
#include "drivers/Sharp/CMT.h"
#include "drivers/Sharp/MZ800.h"

// Map to contain interface name against method to initialise it. The MZ-800 accepts the full set of
// Sharp expansion interfaces (FDD/QD/RAM/ROM cards, RFS, ...); the user selects which to attach.
static t_InterfaceFuncMap interfaceFuncMap[] = {
    {"CMT", false, CMT_Init, CMT_Reset, CMT_PollCB, CMT_TaskProcessor},  // Virtual cassette (simple family).
    {"RFS", false, RFS_Init, RFS_Reset, RFS_PollCB, RFS_TaskProcessor, RFS_mapSFD700Windows},
    {"TZFS", false, TZFS_Init, TZFS_Reset, TZFS_PollCB, TZFS_TaskProcessor},  // TZFS runs in MZ-700-compat mode (Phase 1).
    {"MZ80FIO", false, MZ80FIO_Init, MZ80FIO_Reset, MZ80FIO_PollCB, MZ80FIO_TaskProcessor},
    {"MZ80AFI", false, MZ80AFI_Init, MZ80AFI_Reset, MZ80AFI_PollCB, MZ80AFI_TaskProcessor},
    {"MZ-1E05", false, MZ1E05_Init, MZ1E05_Reset, MZ1E05_PollCB, MZ1E05_TaskProcessor},
    {"MZ-1E14", false, MZ1E14_Init, MZ1E14_Reset, MZ1E14_PollCB, MZ1E14_TaskProcessor},
    {"MZ-1E19", false, MZ1E19_Init, MZ1E19_Reset, MZ1E19_PollCB, MZ1E19_TaskProcessor},
    {"MZ-1E30", false, MZ1E30_Init, MZ1E30_Reset, MZ1E30_PollCB, MZ1E30_TaskProcessor},
    {"MZ-1R12", false, MZ1R12_Init, MZ1R12_Reset, MZ1R12_PollCB, MZ1R12_TaskProcessor},
    {"MZ-1R18", false, MZ1R18_Init, MZ1R18_Reset, MZ1R18_PollCB, MZ1R18_TaskProcessor},
    {"MZ-1R23", false, MZ1R23_Init, MZ1R23_Reset, MZ1R23_PollCB, MZ1R23_TaskProcessor},
    {"MZ-1R37", false, MZ1R37_Init, MZ1R37_Reset, MZ1R37_PollCB, MZ1R37_TaskProcessor},
    {"MZ-8BFI", false, MZ8BFI_Init, MZ8BFI_Reset, MZ8BFI_PollCB, MZ8BFI_TaskProcessor},
    {"E0054PA", false, MZ8BFI_Init, MZ8BFI_Reset, MZ8BFI_PollCB, MZ8BFI_TaskProcessor},
    {"PIO-3034", false, PIO3034_Init, PIO3034_Reset, PIO3034_PollCB, PIO3034_TaskProcessor},
    {"Celestite", false, Celestite_Init, Celestite_Reset, Celestite_PollCB, Celestite_TaskProcessor},
    {"MZ-8BIO3", false, MZ8BIO3_Init, SIOCard_Reset, SIOCard_PollCB, SIOCard_TaskProcessor},
    {"MZ-1E24", false, MZ1E24_Init, SIOCard_Reset, SIOCard_PollCB, SIOCard_TaskProcessor},
};
static const size_t interfaceFuncMapSize = sizeof(interfaceFuncMap) / sizeof(interfaceFuncMap[0]);

static t_MZ800Ctrl MZ800Ctrl;

// True when the TZFS interface is configured on this MZ-800. TZFS boots via the MZ-700 monitor (1Z-013A)
// at 0x0000, which - unlike the MZ-800's own 9Z-504M IPL - does NOT initialise the GDG, and then busy-waits
// on the HBLK (horizontal-blank) bit of $E008 for display sync. On a cold boot the GDG is not scanning,
// HBLK never toggles, and the monitor hangs at PC~0x02D5 before it ever reaches TZFS. mz800InitVideoText()
// below drives the real GDG into MZ-700 text mode so HBLK toggles; it is invoked at Init and Reset ONLY
// when TZFS is configured, so RFS / native-MZ-800 personas are unaffected.
static bool MZ800TzfsActive = false;

// GPIO number of the physical /RESET line (mirrors the PIO-generated z80.pio.h; guarded so this driver does not
// depend on the build-order of the generated header). Used to detect a hardware-reset-switch press.
#ifndef Z80_PIN_RESET
#define Z80_PIN_RESET 38
#endif

// Set by MZ800_Reset when it runs during a HARDWARE reset (real /RESET held low): the physical GDG re-init it
// performs (MZ800_initVideoText) is swallowed because the gate array is held in reset, so the real GDG never
// starts scanning and the 1Z-013A monitor hangs on its $E008 HBLK sync. MZ800_PollCB re-runs the GDG init once
// /RESET has released, so the monitor's HBLK sync completes. (Software/IPL resets do not assert /RESET while
// MZ800_Reset runs, so their init lands directly and this stays clear.)
static bool MZ800ResetVideoPending = false;

// Saved persona ROM-load context (captured at MZ800_Init) so a reset can re-load the pristine TZFS ROM image.
// A floppy-booted OS (MZ-800 CP/M) runs in TZMM_DSKRUN, where 0xE800-0xFFFF is writable block-0 RAM; its BIOS
// (which lives at the top of memory) overwrites TZFS's UROM at 0xE800. Under TZMM_TZFS 0xE800 is read-only ROM
// but it ALIASES THE SAME PSRAM as that RAM view, so the corruption survives the reset: the UROM entry (which
// should be NOP; CALL MZ800_HWINIT; LD A,(WARMSTART)...) becomes the OS's bytes (a bare RET), the 1Z-013A
// monitor's autostart-call to 0xE800 returns instantly, and TZFS never cold-starts (the reported "reset after a
// floppy OS -> bare MONITOR 1Z-013A"). The DSKRUN design intends the block-0 monitor+UROM to be "restored on the
// next reset"; MZ800_restoreTZFSRoms does exactly that by re-running the persona ROM load (data copy from flash),
// repopulating 0x0000-0x0FFF (monitor) and 0xE800-0xE9FF (UROM) with the pristine images.
static t_FlashAppConfigHeader *MZ800_savedAppConfig = NULL;
static t_drvConfig            *MZ800_savedConfig    = NULL;

// Re-load the pristine bank-0 TZFS ROM images (monitor @ 0x0000, UROM @ 0xE800) from flash into PSRAM, undoing a
// floppy-booted OS's clobber so the reset can re-enter TZFS. Only the ROM DATA is re-copied (via
// MZ800_readROMData); the block map is re-asserted separately by TZFS_Reset. No-op if Init never captured the
// config (e.g. a non-TZFS persona).
static void MZ800_restoreTZFSRoms(t_Z80CPU *cpu)
{
    t_FlashAppConfigHeader *appConfig = MZ800_savedAppConfig;
    t_drvConfig            *config    = MZ800_savedConfig;

    if (appConfig == NULL || config == NULL)
        return;

    for (int ifIdx = 0; ifIdx < config->ifCount; ifIdx++)
        for (int romIdx = 0; romIdx < config->ifConfig[ifIdx].romCount; romIdx++)
            Z80CPU_ReadROM(appConfig, config->ifConfig[ifIdx].romConfig[romIdx].romFile, cpu,
                           &config->ifConfig[ifIdx].romConfig[romIdx], MZ800_readROMData, NULL, 0, 0);
}

// Surgical MZ-700-style memory paging for the 0xE0-0xE6 ports, used ONLY when TZFS is the active monitor. Under
// TZFS the machine memory IS TZFS's tranZPUter block 0, so - exactly like the MZ-700 driver - we remap the paged
// windows among tranZPUter blocks (main content in block 0 = MZ700_MEMBANK_0, paged DRAM in block 7 =
// MZ700_MEMBANK_1) and SAVE/RESTORE the 0xD000-0xFFFF window so TZFS's own windows there (incl. TZFS @ 0xE800)
// survive the paging. This replaces the native physical full-rebuild (MZ800_applyMemoryMap), which would map the
// REAL MZ-800 mainboard ROM into those windows (not TZFS's block-0 content) and so break paging programs. Ported
// verbatim from MZ700_IO_MemoryBankPorts. Handles the monitor's boot ROM<->DRAM switch AND MZ-700 program paging.
static void __func_in_RAM(MZ800_tzfsBankSwitch)(t_Z80CPU *cpu, uint8_t port)
{
    if (port == 0xE0 && !MZ800Ctrl.loDRAMen)
    {
        for (int idx = 0x0000; idx < (0x1000 / MEMORY_BLOCK_SIZE); idx++)
            cpu->_membankPtr[idx] = (MEMBANK_TYPE_RAM << 24) | (MZ700_MEMBANK_1 << 16) | (idx * MEMORY_BLOCK_SIZE);
        MZ800Ctrl.loDRAMen = true;
    }
    if (!MZ800Ctrl.inhibit && port == 0xE1 && !MZ800Ctrl.hiDRAMen)
    {
        CMT_unoverlay(cpu);  // capture the real 8255 window, not the CMT overlay, before saving (see MZ-700 driver).
        for (int idx = (0xd000 / MEMORY_BLOCK_SIZE); idx < (0x10000 / MEMORY_BLOCK_SIZE); idx++)
        {
            MZ800Ctrl.upmembankPtr[idx - (0xd000 / MEMORY_BLOCK_SIZE)] = cpu->_membankPtr[idx];
            cpu->_membankPtr[idx] = (MEMBANK_TYPE_RAM << 24) | (MZ700_MEMBANK_1 << 16) | (idx * MEMORY_BLOCK_SIZE);
        }
        MZ800Ctrl.hiDRAMen = true;
        CMT_sync(cpu);
    }
    if ((MZ800Ctrl.loDRAMen && port == 0xE2) || port == 0xE4)
    {
        for (int idx = 0x0000; idx < (0x1000 / MEMORY_BLOCK_SIZE); idx++)
            cpu->_membankPtr[idx] = (MEMBANK_TYPE_ROM << 24) | (MZ700_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
        MZ800Ctrl.loDRAMen = false;
    }
    if ((!MZ800Ctrl.inhibit && MZ800Ctrl.hiDRAMen && port == 0xE3) || (MZ800Ctrl.hiDRAMen && port == 0xE4))
    {
        for (int idx = (0xd000 / MEMORY_BLOCK_SIZE); idx < (0x10000 / MEMORY_BLOCK_SIZE); idx++)
            cpu->_membankPtr[idx] = MZ800Ctrl.upmembankPtr[idx - (0xd000 / MEMORY_BLOCK_SIZE)];
        MZ800Ctrl.hiDRAMen = false;
        CMT_sync(cpu);
    }
    if (port == 0xE4)
        MZ800Ctrl.inhibit = false;
    if (port == 0xE5)
    {
        CMT_unoverlay(cpu);
        for (int idx = (0xd000 / MEMORY_BLOCK_SIZE); idx < (0x10000 / MEMORY_BLOCK_SIZE); idx++)
        {
            MZ800Ctrl.upmembankPtr[idx - (0xd000 / MEMORY_BLOCK_SIZE)] = cpu->_membankPtr[idx];
            cpu->_membankPtr[idx] = (MEMBANK_TYPE_UNKNOWN << 24) | (MZ700_MEMBANK_0 << 16) | (idx * MEMORY_BLOCK_SIZE);
        }
        MZ800Ctrl.inhibit = true;
        CMT_sync(cpu);
    }
    if (MZ800Ctrl.inhibit && port == 0xE6)
    {
        for (int idx = (0xd000 / MEMORY_BLOCK_SIZE); idx < (0x10000 / MEMORY_BLOCK_SIZE); idx++)
            cpu->_membankPtr[idx] = MZ800Ctrl.upmembankPtr[idx - (0xd000 / MEMORY_BLOCK_SIZE)];
        MZ800Ctrl.inhibit = false;
        CMT_sync(cpu);
    }
}

// Map the MZ-800 graphics VRAM window (0x8000-0xBFFF) for the TZFS case, following the GDG DMD mode: in MZ-800 mode
// the CPU's 0x8000-0x9FFF (and 0xA000-0xBFFF in 640-wide mode) is the real display VRAM (physical), so an MZ-800
// program (e.g. a game) draws to the actual screen; in MZ-700 text mode that window is plain block-0 DRAM. The
// surgical bank switch above only pages 0x0000/0xD000, so this handles the separate MZ-800 VRAM plane. Called from
// the GDG (0xCE) handler whenever the DMD register is written while TZFS is active.
static void __func_in_RAM(MZ800_tzfsMapVram)(t_Z80CPU *cpu)
{
    bool mz700   = (MZ800Ctrl.regDMD & MZ800_DMD_MZ700) != 0;
    bool scrw640 = (MZ800Ctrl.regDMD & MZ800_DMD_SCRW640) != 0;
    for (int idx = (0x8000 / MEMORY_BLOCK_SIZE); idx < (0xA000 / MEMORY_BLOCK_SIZE); idx++)  // 0x8000-0x9FFF plane I/II.
        cpu->_membankPtr[idx] = ((!mz700 ? MEMBANK_TYPE_PHYSICAL_VRAM : MEMBANK_TYPE_RAM) << 24)
                              | (MZ800_MEMBANK_RAM << 16) | (idx * MEMORY_BLOCK_SIZE);
    for (int idx = (0xA000 / MEMORY_BLOCK_SIZE); idx < (0xC000 / MEMORY_BLOCK_SIZE); idx++)  // 0xA000-0xBFFF plane III/IV (640).
        cpu->_membankPtr[idx] = (((!mz700 && scrw640) ? MEMBANK_TYPE_PHYSICAL_VRAM : MEMBANK_TYPE_RAM) << 24)
                              | (MZ800_MEMBANK_RAM << 16) | (idx * MEMORY_BLOCK_SIZE);
}

// Bring the MZ-800 video up to the state the 9Z-504M IPL leaves it in, so the 1Z-013A monitor can run.
// Two parts of the native MZ-800 cold-start that the MZ-700 monitor never does:
//   1. GDG into MZ-700 text mode (DMD=8, single-colour read/write format) so the CRTC scans and HBLK ($E008)
//      toggles - otherwise the monitor hangs on its HBLK sync at ~0x02D5.
//   2. Copy the 4K CGROM font into CGRAM (PCG) so text has glyphs - the MZ-800 renders text from CGRAM, and
//      the MZ-700 monitor (which uses the fixed CGROM directly) never primes it.
// Everything here uses the PHYSICAL bus (writePhysicalIO/readPhysicalIO/read/writePhysicalMem), which hits the
// real GDG/gate-array/CGRAM directly and bypasses the emulated I/O + memory map - so TZFS's emulated TZMM map
// is untouched (poking the emulated gate-array ports would rebuild the map and clobber it). Runs at Init/Reset,
// before the Z80 executes the monitor.
static void MZ800_initVideoText(t_Z80CPU *cpu)
{
    // 1. GDG -> MZ-700 text mode (CRTC starts scanning; HBLK begins toggling).
    Z80CPU_writePhysicalIO(cpu, 0xCE, 0x08);   // GDG DMD register = MZ-700 text mode.
    Z80CPU_writePhysicalIO(cpu, 0xCD, 0x01);   // GDG read-format  = single colour.
    Z80CPU_writePhysicalIO(cpu, 0xCC, 0x01);   // GDG write-format = single colour.
    Z80CPU_writePhysicalIO(cpu, 0xE4, 0x01);   // MMIO4: default banking (mapped ROM, CGROM, VRAM) - mirrors the
                                               // 9Z-504M IPL's OUT (MMIO4),A issued right after the DMD write. The
                                               // gate array latches the 0xD000 text window off this; without it an
                                               // emulated GDG (CSP/pZ80sim) leaves 0xD000 on DRAM and text is lost.
                                               // Must precede the IN 0xE0 font prime below (0xE4 clears CGROM map).
    // Seed the emulated DMD shadow to match (we wrote the PHYSICAL GDG directly, bypassing MZ800_IO_GDG which
    // normally tracks it). The map-suppression check reads regDMD to tell "TZFS monitor (MZ-700 text)" from a
    // running MZ-800 program (MZ-700 bit cleared by TZFS's LOADSD14D) - without this it would misread at boot.
    MZ800Ctrl.regDMD = 0x08;                   // MZ-700 text mode (MZ800_DMD_MZ700 set).

    // 2. Prime the PCG: copy the 4K CGROM font into CGRAM. Reading MMIO0 (0xE0) maps CGROM@0x1000 + CGRAM@0xC000
    // on the real gate array; copy over the physical bus; reading MMIO1 (0xE1) restores the normal window. This
    // mirrors the 9Z-504M IPL's `IN MMIO0 / LDIR 0x1000->0xC000 / IN MMIO1` and touches only real hardware.
    Z80CPU_readPhysicalIO(cpu, 0xE0);          // map CGROM@0x1000 + CGRAM@0xC000.
    for (int i = 0; i < 0x1000; i++)
        Z80CPU_writePhysicalMem(cpu, (uint16_t) (0xC000 + i), Z80CPU_readPhysicalMem(cpu, (uint16_t) (0x1000 + i)));
    Z80CPU_readPhysicalIO(cpu, 0xE1);          // unmap CG (restore the normal memory window).

    // 3. Silence the SN76489 PSG (4 channels; latch bytes 9F/BF/DF/FF set each channel's attenuation to max). The
    // MZ-700 monitor never does this, so on an IPL reset the previous program's music would keep playing.
    for (uint8_t v = 0x9F; ; v = (uint8_t) (v + 0x20))
    {
        Z80CPU_writePhysicalIO(cpu, 0xF2, v);  // PPSG.
        if (v == 0xFF)
            break;
    }
}

// ---------------------------------------------------------------------------------------------------
// Read-ROM callback used when loading interface ROM images from FlashRAM (identical to the MZ-700).
// ---------------------------------------------------------------------------------------------------
void MZ800_readROMData(void *ctx, void *cfg, char *buf, int len)
{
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
        uint32_t size = (config->romAddr[loadIdx].size > (uint32_t) len ? (uint32_t) len : config->romAddr[loadIdx].size);
        size = (size > MEMORY_SIZE ? MEMORY_SIZE : size);

        if (config->romAddr[loadIdx].position > (uint32_t) len)
            continue;

        for (uint32_t idx = 0; idx < size; idx++)
        {
            cpu->_z80PSRAM->RAM[dstAddr + idx] = buf[srcAddr + idx];
        }

        // If the ROM is in Bank 0, treat it as mapped into the physical address space.
        if (config->romAddr[loadIdx].bank == 0)
        {
            for (int idx = config->romAddr[loadIdx].addr / MEMORY_BLOCK_SIZE;
                 idx < (config->romAddr[loadIdx].addr + config->romAddr[loadIdx].size) / MEMORY_BLOCK_SIZE;
                 idx++)
            {
                cpu->_membankPtr[idx] = (MEMBANK_TYPE_ROM << 24) | (idx * MEMORY_BLOCK_SIZE);
                cpu->_memAttr[MZ800_MEMBANK_RAM][idx].waitStates = config->romAddr[loadIdx].wait;
                cpu->_memAttr[MZ800_MEMBANK_RAM][idx].tCycSync = config->romAddr[loadIdx].sync == 0 ? false : true;
            }
        }
    }

    return;
}

// ---------------------------------------------------------------------------------------------------
// Virtual-mode interrupt bridging for the MZ-800's Z80-PIO IM2 daisy chain.
//
// In MZ-800 native mode the periodic (timer/vblank) interrupt is vectored in IM2 via the Z80 PIO, which
// after acknowledging an interrupt (INTA) holds its in-service latch until it observes a RETI (ED 4D)
// M1 sequence ON THE REAL BUS to clear it (Z80 daisy-chain semantics - confirmed in the reference
// emulator's pioz80: "only RESET or RETI frees us"). In VIRTUAL mode the ISR and its RETI execute from
// internal PSRAM, so the real PIO never sees the RETI, its in-service latch stays set, and no further
// interrupt can fire - the boot-beep / music PSG streamer (BASIC RAM flag 0x40FA) never advances so the
// machine hangs with only partial sound. MZ-700-mode software (e.g. CP/M) uses IM1/RST-38 with no daisy
// chain and is unaffected - hence CP/M works in virtual mode. Fix mirrors the MZ-2500 driver: after every
// INTA and on every RETI, replay a physical ED 4D M1 sequence so the real PIO's in-service latch clears.
// Installed only in virtual mode; physical mode runs as a vanilla Z80.
// ---------------------------------------------------------------------------------------------------

// Replay a physical RETI (ED 4D on two M1 cycles) so the real Z80-PIO daisy chain clears in-service.
// ED 4D must be planted at a PHYSICAL address that is actually WRITABLE on the real MZ-800, then M1-fetched
// on the bus so the real PIO sees the RETI opcode, then restored. This touches only physical RAM, never the
// internal PSRAM stack the emulated CPU actually uses.
//
// The plant address matters under TZFS. In RFS/native the emulated stack lives in physical RAM, so SP-2 is
// writable. But under TZFS the emulated stack is in internal PSRAM AND the real gate array holds ROM_E000 set
// (required so the $E008 HBLK read returns real GDG status - see MZ800_applyMemoryMap case 112). A native game
// like Flappy runs its stack high (SP ~ 0xFFxx), so SP-2 falls in real mainboard ROM (0xF000-0xFFFF): the ED 4D
// write is swallowed, the M1 fetch returns ROM not RETI, the real PIO in-service latch never clears, and the
// periodic (music/vblank) interrupt fires once then stops - partial draw + no music + hang. Under TZFS plant in
// the always-DRAM 0x2000-0x7FFF window instead (real mainboard DRAM, unused under TZFS since program memory is
// emulated in PSRAM), which is writable regardless of the ROM_0000/ROM_1000/ROM_E000 gate-array state.
static void __func_in_RAM(mz800PhysicalReti)(t_Z80CPU *cpu)
{
    uint16_t addr = MZ800TzfsActive ? 0x2000 : (uint16_t) (cpu->_Z80.sp.uint16_value - 2);
    uint8_t save0 = Z80CPU_readPhysicalMem(cpu, addr);
    uint8_t save1 = Z80CPU_readPhysicalMem(cpu, addr + 1);
    Z80CPU_writePhysicalMem(cpu, addr, 0xED);
    Z80CPU_writePhysicalMem(cpu, addr + 1, 0x4D);
    Z80CPU_fetchPhysicalMem(cpu, addr);                    // M1 fetch - the PIO watches the bus here for ED..4D.
    Z80CPU_fetchPhysicalMem(cpu, addr + 1);
    Z80CPU_writePhysicalMem(cpu, addr, save0);
    Z80CPU_writePhysicalMem(cpu, addr + 1, save1);
}

// INTA handler (installed as cpu->_Z80.inta in virtual mode). Fetch the vector via the core handler
// (physical INTA cycle), then replay a physical RETI so the PIO in-service latch clears even if the ISR
// ends with RET rather than RETI - guaranteeing the next interrupt can fire (self-heals a stuck latch).
uint8_t __func_in_RAM(MZ800_readIntAck)(void *context, uint16_t address)
{
    t_Z80CPU *cpu = (t_Z80CPU *) context;
    uint8_t vector = Z80CPU_readIntAck(context, address);
    mz800PhysicalReti(cpu);
    return vector;
}

// RETI handler (installed as cpu->_Z80.reti in virtual mode). Replay a physical RETI so the real PIO
// sees it, then re-sample /INT (level-sensitive: if still active the interrupt re-fires immediately).
void __func_in_RAM(MZ800_retiHandler)(void *context)
{
    t_Z80CPU *cpu = (t_Z80CPU *) context;
    // This handler REPLACES the default Z80CPU_reti, so it must also perform the software
    // interrupt-source EOI (a fully-emulated device such as a SIO on an expansion card clears its
    // highest in-service latch here) — otherwise that device would interrupt only once.
    if (cpu->swIntReti != NULL)
        cpu->swIntReti(cpu);
    mz800PhysicalReti(cpu);
    Z80_INLINE_INT(&cpu->_Z80, ((((sio_hw_t *) 0xd0000000)->gpio_hi_in & 2) == 0) || cpu->swIntAssert);
}

// ---------------------------------------------------------------------------------------------------
// Rebuild the internal memory map (cpu->_membankPtr) from the current bank flags (MZ800Ctrl.map) and
// the GDG mode (MZ800Ctrl.regDMD). This is the picoZ80 equivalent of the reference emulator's
// per-address read/write decode (memory/memory.c) collapsed into a 512-byte-block bank table.
//
// Region decode (mz700 = DMD bit 3 set, scrw640 = DMD bit 2 set, vram = CGRAM_VRAM flag set):
//   0x0000-0x0FFF : ROM_0000 ? ROM   : RAM
//   0x1000-0x1FFF : ROM_1000 ? ROM   : RAM            (CG-ROM window)
//   0x2000-0x7FFF :                    RAM            (always DRAM)
//   0x8000-0x9FFF : (!mz700 && vram)            ? VRAM : RAM   (MZ-800 graphics plane I/II)
//   0xA000-0xBFFF : (!mz700 && vram && scrw640) ? VRAM : RAM   (MZ-800 graphics plane III/IV, 640 mode)
//   0xC000-0xCFFF : ( mz700 && vram)            ? VRAM : RAM   (MZ-700 CGRAM)
//   0xD000-0xDFFF : ( mz700 && ROM_E000)        ? VRAM : RAM   (MZ-700 text/attribute VRAM)
//   0xE000-0xE7FF : !ROM_E000 ? RAM : (mz700 ? HW-IO : ROM)
//   0xE800-0xFFFF : ROM_E000 ? ROM : RAM
//
// ROM / VRAM / HW-IO regions are served from the physical MZ-800 hardware; DRAM is served from fast
// internal RAM unless the driver is running in physical mode.
// ---------------------------------------------------------------------------------------------------
static void __func_in_RAM(MZ800_applyMemoryMap)(t_Z80CPU *cpu)
{
    bool mz700   = (MZ800Ctrl.regDMD & MZ800_DMD_MZ700) != 0;
    bool scrw640 = (MZ800Ctrl.regDMD & MZ800_DMD_SCRW640) != 0;
    bool vram    = (MZ800Ctrl.map & MZ800_MAP_CGRAM_VRAM) != 0;
    bool rom0000 = (MZ800Ctrl.map & MZ800_MAP_ROM_0000) != 0;
    bool rom1000 = (MZ800Ctrl.map & MZ800_MAP_ROM_1000) != 0;
    bool romE000 = (MZ800Ctrl.map & MZ800_MAP_ROM_E000) != 0;

    // Under TZFS keep CG-ROM@0x1000 out of the CPU space by DEFAULT: a TZFS-launched MZ-800 program keeps its code/data
    // there, and the native IN 0xE0 couples ROM_1000 with the VRAM-window enable, so paging physical CG-ROM over that
    // code would crash it (this is exactly what broke Flappy). The ONE exception is a GENUINE CG-window map - IN 0xE0
    // set MZ800Ctrl.cgWindow - while in MZ-800 mode: an MZ-800 disk OS (2Z-046 BASIC, PCPM CP/M) is loading its PCG font
    // and must read the real CG-ROM@0x1000 and write the real CG-RAM@0xC000, exactly like the 9Z-504M IPL's font prime.
    // Otherwise it reads garbage from DRAM@0x1000 and its text renders as random pixels. Flappy never issues IN 0xE0
    // (it enables the VRAM plane via the DMD-mode hand-off, not the CG window), so cgWindow stays false and it is
    // unaffected; MZ-700-mode programs (S-BASIC/CP/M etc.) are gated out by the !mz700 term and keep the old behaviour.
    bool cgWinTZ = MZ800TzfsActive && MZ800Ctrl.cgWindow && !mz700;
    if (MZ800TzfsActive && !cgWinTZ)
        rom1000 = false;

    bool vram8000 = (!mz700) && vram;
    bool vramA000 = vram8000 && scrw640;
    bool cgram    = (mz700 && vram) || cgWinTZ;   // 0xC000 = physical CG-RAM: MZ-700 CGRAM, or an MZ-800 PCG-font load.
    bool vramD000 = mz700 && romE000;

    for (int idx = 0; idx < MEMORY_PAGE_BLOCKS; idx++)
    {
        uint32_t memType = MEMBANK_TYPE_RAM;            // Default: internal DRAM.

        switch (idx)
        {
        case 0 ... 7:                                   // 0x0000-0x0FFF
            if (rom0000) memType = MEMBANK_TYPE_PHYSICAL;
            break;
        case 8 ... 15:                                  // 0x1000-0x1FFF (CG-ROM)
            if (rom1000) memType = MEMBANK_TYPE_PHYSICAL;
            break;
        case 16 ... 63:                                 // 0x2000-0x7FFF
            break;                                      // Always DRAM.
        case 64 ... 79:                                 // 0x8000-0x9FFF (MZ-800 VRAM)
            if (vram8000) memType = MEMBANK_TYPE_PHYSICAL_VRAM;
            break;
        case 80 ... 95:                                 // 0xA000-0xBFFF (MZ-800 VRAM, 640 mode)
            if (vramA000) memType = MEMBANK_TYPE_PHYSICAL_VRAM;
            break;
        case 96 ... 103:                                // 0xC000-0xCFFF (MZ-700 CGRAM)
            if (cgram) memType = MEMBANK_TYPE_PHYSICAL_VRAM;
            break;
        case 104 ... 111:                               // 0xD000-0xDFFF (MZ-700 VRAM)
            if (vramD000) memType = MEMBANK_TYPE_PHYSICAL_VRAM;
            break;
        case 112:                                       // 0xE000-0xE00F: 8255 + 8253 + GDG status ($E008 = HBLK); E010+ IOCS ROM.
            // On the real MZ-800 this hardware window is gated ONLY by the ROM_E000 map flag, INDEPENDENT of the
            // MZ-700/MZ-800 GDG mode (SharpSoft mz800emu memory.c: memory_internal_read_rom_e000_efff decodes
            // 8255/8253/$E008 whenever MEMORY_MAP_TEST_ROM_E000, in either mode). So a native MZ-800 program reads
            // $E008 for the HBLK video sync exactly like the MZ-700 monitor does - if we shadow-RAM it, the program
            // spins forever on HBLK (this is what left Flappy on a blank screen). Under TZFS keep it PHYSICAL_HW in
            // BOTH modes so the 8253/8255/HBLK stay reachable; also PHYSICAL_HW in RFS's MZ-700 mode (see below).
            if (mz700 || MZ800TzfsActive)
                memType = MEMBANK_TYPE_PHYSICAL_HW;       // 8255/8253/GDG-status - real 8253 free-runs / HBLK poll needs the chip.
            else if (romE000)
                memType = MEMBANK_TYPE_PHYSICAL;
            break;
        case 113 ... 115:                               // 0xE200-0xE7FF (RFS overlay re-claims E200:EFFF in mz700)
            if (romE000) memType = mz700 ? MEMBANK_TYPE_PHYSICAL_HW : MEMBANK_TYPE_PHYSICAL;
            break;
        case 116 ... 127:                               // 0xE800-0xFFFF
            if (romE000) memType = MEMBANK_TYPE_PHYSICAL;
            break;
        }

        // In physical mode the DRAM also lives on the real machine.
        if (memType == MEMBANK_TYPE_RAM && MZ800Ctrl.isPhysical)
            memType = MEMBANK_TYPE_PHYSICAL;

        // DRAM bank select. Normally all of the MZ-800's internal DRAM is PSRAM bank 0 (MZ800_MEMBANK_RAM). But
        // under TZFS the MZ-700-style surgical mapper (MZ800_tzfsBankSwitch, OUT 0xE0) pages 0x0000-0x0FFF from
        // bank 7 (MZ700_MEMBANK_1) - it must, because bank 0's 0x0000-0x0FFF holds the TZFS monitor ROM image that
        // has to survive for the return to the monitor. A native MZ-800 program (e.g. Flappy) unmaps ROM with
        // OUT 0xE0 while still in MZ-700 GDG mode (surgical path -> bank 7) and LDIRs its init/ISR into 0x0100+,
        // THEN switches to MZ-800 mode. If the native map read 0x0000-0x0FFF from bank 0, that copied code would be
        // stranded in bank 7 (bank 0 there is the monitor image) - its ISR-vector install at 0x0038 never runs and
        // the timer interrupt storms. So under TZFS read 0x0000-0x0FFF from bank 7 too, matching the surgical bank;
        // 0x1000+ stays bank 0 (the surgical path never pages it, so it is already consistent). Non-TZFS (RFS) and
        // 0x1000-0xFFFF are unaffected.
        uint8_t ramBank = (MZ800TzfsActive && idx < (0x1000 / MEMORY_BLOCK_SIZE)) ? MZ700_MEMBANK_1 : MZ800_MEMBANK_RAM;

        if (memType == MEMBANK_TYPE_RAM)
        {
            cpu->_membankPtr[idx] = (MEMBANK_TYPE_RAM << 24) | (ramBank << 16) | (idx * MEMORY_BLOCK_SIZE);
            cpu->_memAttr[ramBank][idx].waitStates = 1;
            cpu->_memAttr[ramBank][idx].tCycSync = true;
        }
        else
        {
            cpu->_membankPtr[idx] = (memType << 24) | (MZ800_MEMBANK_RAM << 16) | (idx * MEMORY_BLOCK_SIZE);
            cpu->_memAttr[MZ800_MEMBANK_RAM][idx].waitStates = 0;
            cpu->_memAttr[MZ800_MEMBANK_RAM][idx].tCycSync = false;
        }
    }

    // Now the default MZ-800 map is in place, let each active interface re-apply its memory-map overrides
    // so they win on EVERY rebuild (gate-array 0xE0-0xE6 writes, mode switch, reset) - not just at init.
    // e.g. RFS re-claims its 0x0000 / 0xE300:EFFF / 0xF000:FFFF windows here.
    //
    // ONLY in MZ-700 mode. The RFS monitor (and the RFS S-RAM board it fronts) runs in MZ-700 mode, so its
    // windows must survive gate-array writes there. But an MZ-800-mode disk BASIC (2Z-046, MDS - whether
    // booted via the RFS FL loader or the MZ-1E05 FDC) needs the REAL IOCS ROM + RAM + stack in those same
    // 0xE800/0xF000-0xFFFF windows. Re-overlaying RFS on every rebuild shadowed the IOCS/stack, so BASIC's
    // timer/vblank interrupt (which drives its boot-beep sequencer, RAM flag 0x40FA) never ran and it hung
    // at boot. Skipping the re-apply in MZ-800 mode leaves the clean MZ-800 map for disk BASIC. (Regression
    // vs firmware 2.365, which applied RFS windows only at init so a mode switch naturally cleared them.)
    if (mz700)
    {
        for (size_t i = 0; i < interfaceFuncMapSize; i++)
        {
            if (interfaceFuncMap[i].active && interfaceFuncMap[i].memMapFuncPtr != NULL)
                interfaceFuncMap[i].memMapFuncPtr(cpu);
        }
    }

    // Wire the virtual cassette into the freshly-built map (2026-09-07). The native MZ-800 path
    // rebuilds E000 as the raw PHYSICAL_HW 8255 and previously only CMT_sync'd in the TZFS branch,
    // so the virtual-CMT overlay was never installed on a native boot - the monitor's cassette reads
    // hit real hardware and it sat at "make CMT ready". CMT_sync overlays E000 only while it is the
    // 8255 window (both MZ-700 and MZ-800 modes expose it there) and drops the overlay otherwise, so
    // this is safe in every map state. Mirrors what MZ700.c does at each transition.
    CMT_sync(cpu);
    return;
}

// ---------------------------------------------------------------------------------------------------
// Memory mapper, ports 0xE0-0xE6 (write) and 0xE0/0xE1 (read).
// Port semantics ported from mz800emu memory_map_pwrite / memory_map_pread:
//   OUT 0xE0 : unmap monitor ROM + CG-ROM (0x0000-0x1FFF -> DRAM)
//   OUT 0xE1 : unmap E000 ROM/IO window (also drops MZ-700 VRAM at 0xD000)
//   OUT 0xE2 : map monitor ROM (0x0000-0x0FFF)
//   OUT 0xE3 : map E000 ROM/IO window (also MZ-700 VRAM at 0xD000)
//   OUT 0xE4 : map all; MZ-700 mode then drops CG-ROM + CGRAM/VRAM
//   OUT 0xE5 : EXROM map on  (expansion only - ignored)
//   OUT 0xE6 : EXROM map off (expansion only - ignored)
//   IN  0xE0 : map CG-ROM + CGRAM/VRAM window
//   IN  0xE1 : unmap CG-ROM + CGRAM/VRAM window
// The write is mirrored to the physical mapper so the real machine's VRAM/ROM/IO windows follow the
// emulated state (essential for the MZ-800 VRAM window at 0x8000, which is not at a fixed location).
// ---------------------------------------------------------------------------------------------------
uint8_t __func_in_RAM(MZ800_IO_MemoryBankPorts)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t port = (uint8_t) addr & 0xff;
    bool mz700 = (MZ800Ctrl.regDMD & MZ800_DMD_MZ700) != 0;

    // TZFS active + MZ-700 mode (the TZFS monitor, or an MZ-700-style paging program): the machine memory IS TZFS's
    // tranZPUter block 0, and 0xE0-0xE6 is the MZ-700 gate-array bank switch. Handle it with the MZ-700 driver's
    // SURGICAL block paging (block 0 = main content, block 7 = paged DRAM, with save/restore of the 0xD000-0xFFFF
    // window so TZFS's own windows incl. TZFS @ 0xE800 survive). This covers the monitor's boot ROM<->DRAM switch and
    // MZ-700 program paging (S-BASIC 64K etc.).
    // In MZ-800 NATIVE mode (mz700 == false) a native program is running: it needs a single consistent block-0 map
    // (the surgical two-block scheme splits its address space and breaks it - e.g. 3D Tetris went blank). Fall through
    // to the native gate-array path below; the applyMemoryMap ROM_1000 override keeps its 0x1000-0x1FFF code as DRAM.
    if (MZ800TzfsActive && mz700)
    {
        if (read)
            return (0xFF);                 // Mapper ports are write-only (MZ-700 semantics); floating bus on read.
        MZ800_tzfsBankSwitch(cpu, port);   // Surgical block remap with TZFS-window save/restore.
        Z80CPU_writePhysicalIO(cpu, addr, data);  // Mirror to the real gate array so host VRAM/ROM/IO windows track.
        return (0);
    }

    if (read)
    {
        // Native MZ-800 / RFS: 0xE0/0xE1 reads have a memory-mapper side effect (map/unmap the CG window).
        if (port == 0xE0)
        {
            MZ800Ctrl.map |= (MZ800_MAP_ROM_1000 | MZ800_MAP_CGRAM_VRAM);
            MZ800Ctrl.cgWindow = true;      // Genuine CG-window map (PCG font access) - honour CG-ROM/CG-RAM under TZFS.
            MZ800_applyMemoryMap(cpu);
        }
        else if (port == 0xE1)
        {
            MZ800Ctrl.map &= ~(MZ800_MAP_ROM_1000 | MZ800_MAP_CGRAM_VRAM);
            MZ800Ctrl.cgWindow = false;
            MZ800_applyMemoryMap(cpu);
        }
        // Perform the physical read so the real mapper sees the IORQ and we return the bus value.
        return Z80CPU_readPhysicalIO(cpu, addr);
    }

    // Native MZ-800 / RFS: full physical rebuild from the MZ800Ctrl.map flags.
    switch (port)
    {
    case 0xE0:
        MZ800Ctrl.map &= ~(MZ800_MAP_ROM_0000 | MZ800_MAP_ROM_1000);
        break;
    case 0xE1:
        MZ800Ctrl.map &= ~(MZ800_MAP_ROM_E000);
        break;
    case 0xE2:
        MZ800Ctrl.map |= MZ800_MAP_ROM_0000;
        break;
    case 0xE3:
        MZ800Ctrl.map |= MZ800_MAP_ROM_E000;
        break;
    case 0xE4:
        MZ800Ctrl.map |= (MZ800_MAP_ROM_0000 | MZ800_MAP_ROM_1000 | MZ800_MAP_CGRAM_VRAM | MZ800_MAP_ROM_E000);
        if (mz700)
            MZ800Ctrl.map &= ~(MZ800_MAP_ROM_1000 | MZ800_MAP_CGRAM_VRAM);
        break;
    case 0xE5:
    case 0xE6:
    default:
        // EXROM mapper (expansion card) - not emulated.
        break;
    }

    MZ800_applyMemoryMap(cpu);   // Native path only (the TZFS case returned above via the surgical mapper).

    // Mirror the bank write to the physical mapper so real VRAM/ROM/IO windows track the emulation.
    Z80CPU_writePhysicalIO(cpu, addr, data);

    return (0);
}

// ---------------------------------------------------------------------------------------------------
// GDG Display-Mode register, port 0xCE. We intercept this port to snoop the MZ-700/MZ-800 mode select
// (DMD bit 3) and the 320/640 width (bit 2), since both change the memory-map decode. The write is
// forwarded to the physical GDG so the real video hardware switches mode; reads return GDG status.
// The other GDG ports (0xCC write-format, 0xCD read-format, 0xCF control, 0xF0 palette) need no
// snooping and pass straight through to the physical hardware.
// ---------------------------------------------------------------------------------------------------
uint8_t __func_in_RAM(MZ800_IO_GDG)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (read)
    {
        // 0xCE read = GDG/DMD status from the physical hardware.
        return Z80CPU_readPhysicalIO(cpu, addr);
    }

    uint8_t prevDMD = MZ800Ctrl.regDMD;
    MZ800Ctrl.regDMD = data;

    // Drive the physical GDG so the real display mode changes.
    Z80CPU_writePhysicalIO(cpu, addr, data);

    // A change of mode (MZ-700/MZ-800) or width (320/640) alters the memory-map decode. The physical GDG was already
    // updated above; now update the emulated map. Under TZFS this is the hand-off point between the two memory models:
    //   - entering MZ-800 mode: TZFS's LOADSD14D flipped the GDG and is about to JP into a native MZ-800 program.
    //     Establish a clean native baseline (all block-0 DRAM + the VRAM plane) and clear the surgical paging state,
    //     so the native 0xE0-0xE6 path (above) drives the map. ROM_1000 stays DRAM via the applyMemoryMap override.
    //   - returning to MZ-700 text mode: the program handed control back to the TZFS monitor. Rebuild TZFS's block map
    //     (TZFS_setMemoryMode) so the monitor/UROM/text-VRAM windows return even if the program never issued an MMCFG
    //     latch, and clear the surgical state. This restore is the piece the earlier mode-gated attempt lacked.
    if (((prevDMD ^ data) & (MZ800_DMD_MZ700 | MZ800_DMD_SCRW640)) != 0)
    {
        if (MZ800TzfsActive && (data & MZ800_DMD_MZ700) == 0)
        {
            MZ800Ctrl.map      = MZ800_MAP_CGRAM_VRAM;   // all DRAM (program in block 0) + MZ-800 VRAM plane at 0x8000.
            MZ800Ctrl.loDRAMen = false;
            MZ800Ctrl.hiDRAMen = false;
            MZ800Ctrl.inhibit  = false;
            MZ800Ctrl.cgWindow = false;                  // fresh native baseline - a later IN 0xE0 re-arms the CG window.
            MZ800_applyMemoryMap(cpu);
        }
        else if (MZ800TzfsActive)
        {
            MZ800Ctrl.loDRAMen = false;
            MZ800Ctrl.hiDRAMen = false;
            MZ800Ctrl.inhibit  = false;
            MZ800Ctrl.cgWindow = false;
            TZFS_setMemoryMode(cpu, TZFS_currentMemoryMode());   // restore TZFS's monitor/UROM/text-VRAM block map.
        }
        else
        {
            MZ800_applyMemoryMap(cpu);   // Native MZ-800 / RFS: normal full rebuild.
        }
    }

    return (0);
}

// ---------------------------------------------------------------------------------------------------
// I/O handler for unconnected SIO ports (RS-232C at 0xB0-0xB3), returning idle Z80-SIO status so that
// MZ-700-mode BASIC does not spin on SIO status polls when no RS-232C board is present. Identical to
// the MZ-700 driver.
// ---------------------------------------------------------------------------------------------------
uint8_t __func_in_RAM(MZ800_IO_SIO_NotPresent)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (read)
    {
        uint8_t port = addr & 0x03;
        if (port == 1 || port == 3)
            return 0x2C;                                // TX buffer empty + EOM + CTS = idle.
        return 0x00;
    }
    return 0;
}

// Debug handler: any byte written to port 0x50 is sent to the debug channel.
uint8_t __func_in_RAM(MZ800_IO_Debug)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (read)
        return (0xFF);
    debug_putchar(data);
    return (0);
}

// ---------------------------------------------------------------------------------------------------
// Reset handler. Restore the power-on memory map and re-tame the cassette/clock 8253 (MZ-700 mode),
// then propagate the reset to any installed interface cards.
// ---------------------------------------------------------------------------------------------------
uint8_t MZ800_Reset(t_Z80CPU *cpu)
{
    uint8_t result = 1;                                 // Allow hardware reset.

    // Restore the power-on bank layout. Leave the GDG mode shadow as-is; the monitor reprograms the
    // DMD register during start-up and our 0xCE snoop will follow it.
    MZ800Ctrl.map = MZ800_MAP_RESET;
    // Reset the TZFS surgical-paging state so a fresh boot/reset starts with monitor ROM at 0x0000 and the
    // 0xD000-0xFFFF (TZFS/IO) window intact (matches the MZ-700 driver's power-on state).
    MZ800Ctrl.loDRAMen = false;
    MZ800Ctrl.hiDRAMen = false;
    MZ800Ctrl.inhibit  = false;
    MZ800Ctrl.cgWindow = false;
    MZ800_applyMemoryMap(cpu);

    // The MZ-800 gate-array memory mapper is reset only by the manual RESET switch (RC debounce into
    // the gate array), which we cannot drive directly. On a software/web reset it therefore still
    // holds the running application's banking (e.g. CP/M maps DRAM at 0x0000), so the CPU would
    // restart into the application instead of the IPL. Mimic the manual reset by mapping the
    // monitor / CG / IOCS ROMs back via the gate array (OUT 0xE4), placing the IPL reset vector at
    // 0x0000. This runs during Z80CPU_reset — before /RESET is pulsed and before any further
    // application opcode executes — so there is no race with the program re-banking RAM.
    Z80CPU_writePhysicalIO(cpu, 0xE4, 0x00);   // gate array: map all ROM (boot state)

    // Clear the RFS / MZF work area so a cold start is simulated (see MZ700_Reset for rationale).
    for (uint16_t a = 0x1000; a < 0x1168; a++)
    {
        uint8_t block = a / MEMORY_BLOCK_SIZE;
        uint32_t membankptr = cpu->_membankPtr[block];
        uint8_t memType = membankptr >> 24;
        if (memType == MEMBANK_TYPE_RAM || memType == MEMBANK_TYPE_ROM)
        {
            uint32_t RAMaddr = membankptr & 0x7fffff;
            uint16_t blockaddr = a & (MEMORY_BLOCK_SIZE - 1);
            cpu->_z80PSRAM->RAM[RAMaddr + blockaddr] = 0;
        }
    }

    // MZ-700 mode: the 8253 (memory-mapped at 0xE004-0xE007) has no reset pin and may still hold a
    // small counter from a previous BASIC session, flooding the Z80 with RST 38H interrupts before the
    // monitor reprograms it. Reprogram channel 2 (mode 0, 43200 count) and mask PC2, exactly as the
    // MZ-700 driver does. In MZ-800 mode these addresses are ROM and the writes are harmless.
    Z80CPU_writePhysicalMem(cpu, 0xE007, 0xB0);
    Z80CPU_writePhysicalMem(cpu, 0xE006, 0xC0);
    Z80CPU_writePhysicalMem(cpu, 0xE006, 0xA8);
    Z80CPU_writePhysicalMem(cpu, 0xE003, 0x04);

    // TZFS boots via the MZ-700 (1Z-013A) monitor, which never inits the GDG and then hangs on the HBLK sync
    // ($E008) unless the GDG is scanning. On reset, re-establish MZ-700 text mode + reprime the PCG font so the
    // monitor can sync and display - the native MZ-800 IPL would do this, but 1Z-013A does not. (See
    // MZ800_initVideoText; gated on TZFS so RFS / native-MZ-800 personas are untouched.)
    //
    // But on a HARDWARE reset (reset switch) the real /RESET is held low while this runs, so the gate array /
    // GDG are in reset and swallow these writes - the GDG never starts scanning and the monitor hangs on HBLK
    // (this is exactly why the reset switch blanked+hung after a native MZ-800 program, while IPL/software reset
    // - which does not assert /RESET here - worked). Detect that case (/RESET currently low) and defer the GDG
    // init to MZ800_PollCB, which re-runs it once /RESET has released and the real GDG can latch it.
    if (MZ800TzfsActive)
    {
        MZ800_initVideoText(cpu);                       // lands immediately for software/IPL resets.
        // Re-arm the poll GDG re-init ONLY for a HARDWARE reset. The reset switch resets the real GDG, so the init
        // above is swallowed (gate array held in reset) and must be replayed by MZ800_PollCB once /RESET releases.
        // We detect it by /RESET still being asserted (low) here - reliable now because Z80CPU_reset holds a settle
        // delay before calling us on a physical reset. A SOFTWARE/IPL reset does NOT assert /RESET, so the init above
        // already landed; re-running it from the poll ~250ms later would fire MID-BOOT and derail e.g. a disk-BASIC
        // FDC boot (a GDG/PCG re-poke while the loader is streaming). So do NOT re-arm for software/IPL resets.
        if (!gpio_get(Z80_PIN_RESET))
            MZ800ResetVideoPending = true;

        // Restore TZFS after a floppy-booted MZ-800 OS. A floppy-booted OS (MZ-800 CP/M / disk BASIC) ran in the paged
        // banks - block 7 for the low 4K and, once it OUT 0xE1'd, for 0xD000-0xFFFF - so TZFS's monitor image at
        // 0x0000-0x0FFF and its UROM at 0xE800-0xFFFF in block 0 SURVIVED; only block 0's DRAM work area (0x1000-0xCFFF)
        // was used. So re-apply TZFS's block map: the applyMemoryMap + OUT 0xE4 above install the NATIVE reset vector at
        // 0x0000 (correct for RFS / native MZ-800), but under TZFS 0x0000 must be the block-0 SA1510 monitor so the
        // reset re-enters TZFS. Then force a COLD boot: block 0's WARMSTART (0xEC80) is still 1 from TZFS's original
        // boot, so the 0xE800 UROM would warm-enter the monitor over the OS-clobbered work area and loop (the reported
        // "monitor loop / TZFS not loaded"). Clearing it makes the UROM re-establish TZMM_TZFS and cold-start the RAM
        // monitor, exactly like the first boot. Gated on TZFS, so native/RFS resets are untouched.
        // Restore TZFS + force a cold boot ONLY when returning from a floppy-booted MZ-800 OS - i.e. TZFS's mode was left
        // at TZMM_DSKRUN by GETBOOTDSK. Such an OS clobbered block 0's DRAM work area and left WARMSTART=1, so the 0xE800
        // UROM would warm-enter the monitor over that garbage and leave the 1Z-013A monitor on screen; clearing WARMSTART
        // makes it re-establish TZMM_TZFS + cold-start the RAM monitor. TZFS_Reset (interface loop, run AFTER this via
        // interfaceFuncMap) then re-asserts the map; here we only add the cold-boot flag clear for the DSKRUN return.
        //
        // Discriminator is TZMM_DSKRUN ALONE. No Z80 reset occurs anywhere on the floppy-load path (GETBOOTDSK does
        // OUT MMCFG + JP (HL), never a reset), so the ONLY time a reset is seen with mode==TZMM_DSKRUN is a genuine
        // reset (physical switch or web/soft reset) after a floppy OS has run - always a case we want to cold-boot back
        // into TZFS. The earlier extra `!gpio_get(Z80_PIN_RESET)` (require /RESET still asserted) was added to dodge a
        // "disk-load reset" that does not actually exist, and it silently failed the restore whenever the reset pulse
        // released before MZ800_Reset sampled the pin - which is why the switch fell through to the native 1Z-013A
        // monitor. Dropped. (The pcpm80 boot regression once blamed on this restore was really the 8253 RST-38H flood,
        // fixed separately in GETBOOTDSK.)
        if (TZFS_currentMemoryMode() == TZMM_DSKRUN)
        {
            TZFS_setMemoryMode(cpu, TZMM_TZFS);         // so 0xEC80 resolves to block 0 for the write below.
            // Re-load the pristine block-0 ROM (monitor @ 0x0000 + UROM @ 0xE800): the floppy OS's BIOS overwrote the
            // UROM (0xE800-0xFFFF is writable RAM under DSKRUN, aliasing the same PSRAM the TZMM_TZFS ROM view reads),
            // so its entry became a bare RET and the 1Z-013A monitor's autostart-call to it fell straight through to the
            // bare monitor. Restoring it lets that call re-enter TZFS's cold-start. Do this BEFORE clearing WARMSTART.
            MZ800_restoreTZFSRoms(cpu);
            // Force a COLD boot: WARMSTART (0xEC80, in block-0 RAM the OS also clobbered) is cleared so the freshly
            // restored UROM takes its cold path (OUT MMCFG TZMM_TZFS; JP MROMADDR) instead of warm-entering over garbage.
            uint32_t wmb  = cpu->_membankPtr[0xEC80 / MEMORY_BLOCK_SIZE];
            uint32_t wadr = (wmb & 0x7fffff) + (0xEC80 & (MEMORY_BLOCK_SIZE - 1));
            cpu->_z80PSRAM->RAM[wadr] = 0x00;           // WARMSTART = 0 -> UROM cold-boots.
        }
    }

    // Reset installed interface cards.
    for (size_t i = 0; i < interfaceFuncMapSize; i++)
    {
        if (interfaceFuncMap[i].active)
            result |= interfaceFuncMap[i].resetFuncPtr(cpu);
    }

    return (result);
}

// Poll callback - dispatch to installed interface cards (kept minimal for emulation timing).
uint8_t __func_in_RAM(MZ800_PollCB)(t_Z80CPU *cpu)
{
    uint8_t result = 0;

    // Hardware-reset GDG recovery: MZ800_Reset could not init the real GDG while /RESET was held low, so the
    // monitor is spinning on its $E008 HBLK sync. Now that /RESET has released, drive the GDG into MZ-700 text
    // mode (and reprime the PCG) so HBLK toggles and the monitor's sync loop completes. One-shot.
    if (MZ800ResetVideoPending && gpio_get(Z80_PIN_RESET))
    {
        MZ800_initVideoText(cpu);
        MZ800ResetVideoPending = false;
    }

    for (size_t i = 0; i < interfaceFuncMapSize; i++)
    {
        if (interfaceFuncMap[i].active)
            result |= interfaceFuncMap[i].pollFuncPtr(cpu);
    }
    return (result);
}

// Task processor - dispatch external tasks (e.g. disk change) to installed interface cards.
uint8_t MZ800_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
{
    uint8_t result = 0;
    for (size_t i = 0; i < interfaceFuncMapSize; i++)
    {
        if (interfaceFuncMap[i].active)
            result |= interfaceFuncMap[i].taskFuncPtr(cpu, task, param);
    }
    return (result);
}

// ---------------------------------------------------------------------------------------------------
// Driver entry point. Configures the emulation as a Sharp MZ-800.
//   ifName != NULL, config == NULL : validate an interface name against the supported set.
//   ifName == NULL, config != NULL : configure the driver.
// ---------------------------------------------------------------------------------------------------
uint8_t MZ800_Init(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, t_drvConfig *config, const char *ifName)
{
    uint8_t result = 0;

    // Interface-name validation request.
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
        // Driver configuration request.
        bool isPhysical = config->isPhysical;

        // Initialise the control state and build the power-on memory map. regDMD = 0 selects native
        // MZ-800 mode; the monitor sets the real mode (and our snoop follows) during start-up.
        MZ800Ctrl.isPhysical = isPhysical;
        MZ800Ctrl.regDMD = 0;
        MZ800Ctrl.map = MZ800_MAP_RESET;

        // Clear per-byte memory-mapped I/O handlers.
        for (int idx = 0; idx < MEMORY_PAGE_SIZE; idx++)
            cpu->_z80PSRAM->memioPtr[idx] = (t_MemoryFunc) NULL;
        memset(cpu->memioMap, 0, MEMIO_BITMAP_SIZE);

        // Seed memPtr and then lay out the banked memory map from the reset flags.
        for (int idx = 0; idx < MEMORY_PAGE_BLOCKS; idx++)
            cpu->_z80PSRAM->memPtr[idx] = 0x00000000;
        MZ800_applyMemoryMap(cpu);

        // Install I/O port handlers. Everything not listed here falls through to the physical MZ-800
        // hardware (GDG write/read-format/palette, PSG 0xF2, PPI 0xD0-D3, CTC 0xD4-D7, FDC 0xD8-DF,
        // joysticks, Z80-PIO printer 0xFC-FF, QuickDisk 0xF4-F7).
        for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
        {
            t_MemoryFunc ioPtr = (t_MemoryFunc) NULL;
            if (!isPhysical)
            {
                // RS-232C SIO stub for MZ-700-mode BASIC.
                if ((idx & 0xff) >= 0xB0 && (idx & 0xff) <= 0xB3)
                    ioPtr = (t_MemoryFunc) MZ800_IO_SIO_NotPresent;

                // Memory mapper ports 0xE0-0xE6 (these are not 16-bit decoded, mask the MSB).
                if ((idx & 0xff) >= MZ800_PORT_MMAP_LO && (idx & 0xff) <= MZ800_PORT_MMAP_HI)
                    ioPtr = (t_MemoryFunc) MZ800_IO_MemoryBankPorts;

                // GDG Display-Mode register 0xCE - snooped for the MZ-700/MZ-800 mode select.
                if ((idx & 0xff) == MZ800_PORT_GDG_DMD)
                    ioPtr = (t_MemoryFunc) MZ800_IO_GDG;
            }
            // Debug output handler.
            if ((idx & 0xff) == 0x50)
                ioPtr = (t_MemoryFunc) MZ800_IO_Debug;

            cpu->_z80PSRAM->ioPtr[idx] = ioPtr;
        }

        // Virtual mode: bridge the Z80-PIO IM2 daisy chain to the physical bus, for native MZ-800 software
        // that vectors its periodic interrupt through the real Z80 PIO (IM2). The PIO holds its in-service
        // latch until it sees a RETI (ED 4D) M1 sequence on the real bus; a PSRAM-resident ISR's RETI never
        // reaches it, so replay a physical RETI after each INTA and on each RETI so the latch clears (mirrors
        // the MZ-2500 driver). NB: this is NOT what an IM1/RST-38 timer program needs - e.g. Flappy runs IM1
        // with the 8253 output wired straight to /INT, cleared by its ISR reloading the timer; its earlier
        // "storm" was actually a memory-bank stranding bug (see the 0x0000-0x0FFF bank-7 note in
        // MZ800_applyMemoryMap), not a PIO issue. Physical mode runs as a vanilla Z80.
        if (!isPhysical)
        {
            cpu->_Z80.inta = MZ800_readIntAck;
            cpu->_Z80.reti = MZ800_retiHandler;
        }

        // Register debug shell hooks for this machine.
#ifdef INCLUDE_DBGSH
        cpu->dbgHooks.machineName = "MZ-800";
#endif

        // Install the reset / poll / task handlers.
        config->resetPtr = MZ800_Reset;
        config->pollPtr = MZ800_PollCB;
        config->taskPtr = MZ800_TaskProcessor;

        // Remember the ROM-load context so a reset can re-load the pristine block-0 ROM (monitor + TZFS UROM) after
        // a floppy-booted OS clobbers it in TZMM_DSKRUN (see MZ800_restoreTZFSRoms).
        MZ800_savedAppConfig = appConfig;
        MZ800_savedConfig    = config;

        // Configure each attached interface (load its ROM images, then initialise it).
        for (int ifIdx = 0; ifIdx < config->ifCount; ifIdx++)
        {
            for (int romIdx = 0; romIdx < config->ifConfig[ifIdx].romCount; romIdx++)
            {
                if (Z80CPU_ReadROM(appConfig,
                                   config->ifConfig[ifIdx].romConfig[romIdx].romFile,
                                   cpu,
                                   &config->ifConfig[ifIdx].romConfig[romIdx],
                                   MZ800_readROMData,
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
    }

    // TZFS boots through the 1Z-013A (MZ-700) monitor which never inits the GDG and then hangs on the HBLK
    // sync ($E008) unless the GDG is already scanning. If TZFS is the active monitor, drive the real GDG into
    // MZ-700 text mode now (before the Z80 runs) so the cold-boot monitor can sync. See MZ800_initVideoText.
    MZ800TzfsActive = false;
    for (size_t i = 0; i < interfaceFuncMapSize; i++)
    {
        if (interfaceFuncMap[i].active && strcasecmp(interfaceFuncMap[i].interfaceFuncName, "TZFS") == 0)
        {
            MZ800TzfsActive = true;
            break;
        }
    }
    if (MZ800TzfsActive)
        MZ800_initVideoText(cpu);
    // NB: we deliberately do NOT report HWMODE_MZ800 to TZFS's CPLD register here. Doing so sets HWMODEL=5, which
    // makes TZFS's LOADSD14D flip the GDG into MZ-800 NATIVE mode for EVERY loaded program (tzfs.asm) - correct for a
    // native game but it breaks disk BASIC (which runs in MZ-700 text mode) -> floppy boot hangs. The MZ-800 real-CMT
    // read timing is instead handled by a BUILD_MZ800 case in TZFS's K-series CMTSETDLY branch (tzfs_bank3.asm), which
    // needs no model change. (TZFS_setHwModel exists for when the native-load paths are made disk-BASIC-safe.)

    return (result);
}
