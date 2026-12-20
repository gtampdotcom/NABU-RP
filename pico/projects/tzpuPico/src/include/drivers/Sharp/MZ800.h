/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ800.h
// Created:         Jun 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Sharp MZ-800
//                  Host driver for the Sharp MZ-800, the successor to the MZ-700/MZ-1500. The MZ-800
//                  has two runtime modes selected by the GDG Display-Mode register (DMD, port 0xCE):
//                    - MZ-700 mode : behaves like an MZ-700 (memory-mapped I/O at 0xE000, text VRAM
//                                    at 0xD000), and
//                    - MZ-800 mode : native graphics (GDG 320x200/640x200, palette) with a different
//                                    memory-bank scheme and port-mapped I/O at 0xCC-0xD7.
//                  This single driver handles both sub-modes, tracking the DMD mode bit and
//                  reconfiguring the internal memory map on the fly. Video, sound, keyboard and the
//                  floppy/QD controllers are left on the physical MZ-800 hardware; the driver owns the
//                  memory map (bank switching via ports 0xE0-0xE6) and routes I/O.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Jun 2026 v1.0 - Initial write, modelled on MZ700.c/MZ1500.c. MZ-800 memory-bank and
//                                   GDG semantics ported from the reference mz800emu source
//                                   (SharpSoft/MZ-800/EMU/Linux/src/{port.c,memory/memory.c,gdg/gdg.h}).
//                  Aug 2026      - Added the cgWindow flag to t_MZ800Ctrl for the TZFS PCG-font CG-ROM/CG-RAM
//                                   window (TZFS v1.8.3 floppy-boot support).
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

#ifndef MZ800_H
#define MZ800_H

#include "drivers/Sharp/MZ.h"
#include "drivers/Sharp/WD1773.h"
#include "drivers/Sharp/QDDrive.h"

// Constants.

// PSRAM bank used for the MZ-800's internal (virtualised) 64K DRAM. ROM and VRAM regions are served
// from the physical machine rather than internal RAM, so a single bank is sufficient for the DRAM.
#define MZ800_MEMBANK_RAM      0

// Memory-map flag bits. These mirror the MEMORY_MAP_FLAG_* set of the reference mz800emu
// (memory/memory.h) and are updated by the bank-switch ports 0xE0-0xE6 (see MZ800_IO_MemoryBankPorts).
//   ROM_0000   : 0x0000-0x0FFF shows monitor ROM (else DRAM).
//   ROM_1000   : 0x1000-0x1FFF shows CG-ROM      (else DRAM).
//   CGRAM_VRAM : enables the character/graphics VRAM window (location depends on MZ-700/MZ-800 mode).
//   ROM_E000   : 0xE000-0xFFFF shows ROM/IO (else DRAM); in MZ-700 mode also gates VRAM at 0xD000.
#define MZ800_MAP_ROM_0000     (1 << 0)
#define MZ800_MAP_ROM_1000     (1 << 1)
#define MZ800_MAP_CGRAM_VRAM   (1 << 2)
#define MZ800_MAP_ROM_E000     (1 << 3)

// Power-on / reset memory map: monitor ROM, CG-ROM and the E000 ROM/IO window all mapped, no VRAM.
#define MZ800_MAP_RESET        (MZ800_MAP_ROM_0000 | MZ800_MAP_ROM_1000 | MZ800_MAP_ROM_E000)

// GDG Display-Mode register (DMD, port 0xCE) flag bits (mz800emu gdg/gdg.h).
//   MZ700  : 1 = MZ-700 compatibility mode, 0 = native MZ-800 mode.
//   SCRW640: 1 = 640-wide graphics (2 planes, uses VRAM at 0xA000 too), 0 = 320-wide.
//   HICOLOR: 1 = 16-colour, 0 = 4-colour.
//   VBANK  : 1 = alternate VRAM bank.
#define MZ800_DMD_MZ700        (1 << 3)
#define MZ800_DMD_SCRW640      (1 << 2)
#define MZ800_DMD_HICOLOR      (1 << 1)
#define MZ800_DMD_VBANK        (1 << 0)

// MZ-800 GDG / memory-mapper I/O ports.
#define MZ800_PORT_GDG_WF      0xCC      // GDG write-format register.
#define MZ800_PORT_GDG_RF      0xCD      // GDG read-format register.
#define MZ800_PORT_GDG_DMD     0xCE      // GDG display-mode register (write) / status (read).
#define MZ800_PORT_GDG_CTRL    0xCF      // GDG control / scroll.
#define MZ800_PORT_GDG_PAL     0xF0      // GDG palette register (write).
#define MZ800_PORT_MMAP_LO     0xE0      // Memory mapper low port  (0xE0).
#define MZ800_PORT_MMAP_HI     0xE6      // Memory mapper high port (0xE6).

// Struct for controlling the MZ-800 host state.
typedef struct
{
    bool     isPhysical;                                    // Driver running against physical RAM (true) or internal RAM (false).
    uint8_t  map;                                           // Current memory-map flags (MZ800_MAP_*).
    uint8_t  regDMD;                                        // Shadow of the GDG DMD register (mode select).
    // Surgical MZ-700-style bank state, used ONLY when TZFS is the active monitor. In that mode the machine's
    // memory IS TZFS's tranZPUter block 0, so the 0xE0-0xE6 memory-mapper is handled like the MZ-700 driver -
    // remapping the paged windows among tranZPUter blocks with save/restore so TZFS's 0xD000-0xFFFF windows
    // (incl. TZFS @ 0xE800) survive - rather than the physical MZ800Ctrl.map rebuild used in native mode.
    bool     loDRAMen;                                      // 0x0000-0x0FFF is paged DRAM (block 7) rather than monitor ROM (block 0).
    bool     hiDRAMen;                                      // 0xD000-0xFFFF is paged DRAM (block 7) rather than the saved TZFS/IO windows.
    bool     inhibit;                                       // Upper 12K (0xD000-0xFFFF) inhibited.
    bool     cgWindow;                                      // CG-ROM@0x1000 + CG-RAM@0xC000 window explicitly mapped by IN 0xE0
                                                            // (unmapped by IN 0xE1). Distinguishes a genuine PCG-font access from
                                                            // the DMD-mode VRAM-plane enable, so under TZFS an MZ-800-mode OS that
                                                            // loads a PCG font reaches the real CG-ROM/CG-RAM (Flappy never uses
                                                            // IN 0xE0, so it is unaffected). See MZ800_applyMemoryMap.
    uint32_t upmembankPtr[MZ700_UPPERMEM_BLOCKS];           // Saved 0xD000-0xFFFF block mappings (incl. TZFS) for restore.
} t_MZ800Ctrl;

// Private prototypes.
void    MZ800_readROMData(void *ctx, void *cfg, char *buf, int len);
uint8_t MZ800_IO_MemoryBankPorts(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ800_IO_GDG(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ800_IO_SIO_NotPresent(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ800_IO_Debug(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ800_Reset(t_Z80CPU *cpu);
uint8_t MZ800_PollCB(t_Z80CPU *cpu);
uint8_t MZ800_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);
uint8_t MZ800_Init(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, t_drvConfig *config, const char *ifName);

#endif  // MZ800_H
