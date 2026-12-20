/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ1500.h
// Created:         May 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Sharp MZ-1500
//                  This file contains setup and drivers to mimic a Sharp MZ-1500 machine internally to
//                  increase speed through use of internal RAM and provide virtual expansion drivers.
//                  The MZ-1500 is a superset of the MZ-700 with an inbuilt QD drive instead of CMT,
//                  a PCG (Programmable Character Generator), stereo PSG sound (SN76489AN), and a
//                  Z80PIO-based printer interface replacing the MZ-700's simple latch.
//                  Dip switches select MZ-700 mode or MZ-1500 mode at boot.
//
//                  MZ-1500 memory map:
//                    0000-0FFF : Monitor ROM (or DRAM via bank switching)
//                    1000-CFFF : DRAM
//                    D000-D3FF : Text VRAM
//                    D400-D7FF : PCG VRAM 1 (MZ-1500 only, PCGN[7:0])
//                    D800-DBFF : Attribute VRAM (FC, BC, ATB)
//                    DC00-DFFF : PCG VRAM 2 (MZ-1500 only, PCGN[9:8] + PCGE)
//                    E000-E003 : 8255 PPI
//                    E004-E007 : 8253 PIT
//                    E008      : LS367 (joystick, HBLK, TEMPO) / GATE
//                    E009      : PSG (simultaneous L+R write, MZ-1500 only)
//                    E010-E012 : PCG-RAM control (MZ-1500 only)
//                    E800-EFFF : User ROM / expansion ROM
//                    F000-FFFF : PCG-RAM/CG-ROM bank (MZ-1500) or FDD ROM (MZ-700)
//
//                  MZ-1500 I/O ports (beyond MZ-700):
//                    E5h (W)   : PCG bank open + select (bits 0-1: 00=CGROM, 01=blue, 10=red, 11=green)
//                    E6h (W)   : PCG bank close
//                    E9h (W)   : PSG SN76489AN simultaneous (both L+R channels)
//                    F0h (W)   : Text/PCG priority + PCG display enable
//                    F1h (W)   : Palette
//                    F2h (W)   : PSG SN76489AN left channel
//                    F3h (W)   : PSG SN76489AN right channel
//                    F4h-F7h   : QD I/F via Z80A-SIO (inbuilt, same as MZ-1E19)
//                    FCh-FFh   : Printer via Z80PIO (replaces MZ-700 simple printer latch)
//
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

#ifndef MZ1500_H
#define MZ1500_H

#include "drivers/Sharp/MZ.h"
#include "drivers/Sharp/WD1773.h"
#include "drivers/Sharp/QDDrive.h"

// Constants.
#define MZ1500_MEMBANK_0       0         // Primary RAM bank.
#define MZ1500_MEMBANK_1       1         // RAM bank to use for paging in RAM.
#define MZ1500_MEMBANK_CGROM   39        // Bank for CG-ROM storage (D000-DFFF = 4K). Banks 40-63 reserved for RFS.
#define MZ1500_UPPERMEM_BLOCKS 64        // Number of blocks in the upper paged 12K RAM.

// PCG constants.
#define MZ1500_PCG_BANK_CGROM  0         // CG-ROM (character generator ROM).
#define MZ1500_PCG_BANK_BLUE   1         // PCG blue colour plane.
#define MZ1500_PCG_BANK_RED    2         // PCG red colour plane.
#define MZ1500_PCG_BANK_GREEN  3         // PCG green colour plane.
#define MZ1500_PCG_BANK_BLOCKS 16        // Blocks for F000-FFFF (16 × 512B = 8KB).

// Machine sub-mode — selectable by dip switch on real hardware.
typedef enum
{
    MZ1500_MODE_MZ700  = 0,              // Running in MZ-700 compatibility mode.
    MZ1500_MODE_MZ1500 = 1               // Running in native MZ-1500 mode.
} t_MZ1500Mode;

// Saved memioPtr entry for DRAM/MMIO switching.
// On real hardware, virtual devices (RFS etc.) at 0xE800-0xEFFF are not on the bus when DRAM is
// selected. We save and NULL their memioPtr entries on E1, restore on E3/E4.
#define MZ1500_MAX_SAVED_MEMIO 32
#ifndef SAVED_MEMIO_ENTRY_DEFINED
#define SAVED_MEMIO_ENTRY_DEFINED
typedef struct
{
    uint16_t addr;
    t_MemoryFunc func;
} t_savedMemioEntry;
#endif

// Struct for controlling the virtual MZ-1500 state.
typedef struct
{
    t_MZ1500Mode mode;                                          // MZ-700 or MZ-1500 sub-mode.
    uint8_t regCtrl;                                            // Control register.
    bool loDRAMen;                                              // Lower bank 0000:0FFF DRAM enabled, else monitor.
    bool hiDRAMen;                                              // Higher bank D000:FFFF DRAM enabled, else memory mapped I/O.
    bool inhibit;                                               // Inhibit access to upper 12K address range.
    uint32_t upmembankPtr[MZ1500_UPPERMEM_BLOCKS];              // 12K mirror pointers for bank switching.
    t_savedMemioEntry upMemio[MZ1500_MAX_SAVED_MEMIO];          // Saved memioPtr entries for DRAM switching.
    uint8_t upMemioCount;                                       // Number of saved memioPtr entries.

    // MZ-1500-specific PCG state.
    bool pcgBankOpen;                                           // True when PCG bank is mapped at F000-FFFF.
    uint8_t pcgBankSelect;                                      // Active PCG bank (0=CGROM, 1=blue, 2=red, 3=green).
    uint8_t pcgPriority;                                        // Text/PCG priority register (F0h).
    uint8_t pcgPalette;                                         // Palette register (F1h).
    uint32_t pcgSavedBankPtr[MZ1500_PCG_BANK_BLOCKS];           // Saved F000-FFFF bank ptrs when PCG bank is open.
} t_MZ1500Ctrl;

// Private prototypes.
void MZ1500_readFileData(void *ctx, void *cfg, int filepos, char *buf, int len);
void MZ1500_readROMData(void *ctx, void *cfg, char *buf, int len);
uint8_t MZ1500_IO_MemoryBankPorts(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ1500_IO_SIO_NotPresent(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ1500_IO_PIT(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ1500_IO_PSG(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ1500_IO_PCG(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ1500_IO_Debug(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ1500_PollCB(t_Z80CPU *cpu);
uint8_t MZ1500_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);
uint8_t MZ1500_Init(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, t_drvConfig *config, const char *ifName);

#endif  // MZ1500_H
