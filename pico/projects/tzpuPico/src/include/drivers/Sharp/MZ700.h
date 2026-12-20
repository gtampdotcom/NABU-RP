/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ700.h
// Created:         Sep 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Sharp MZ700
//                  This file contains setup and drivers to mimic a Sharp MZ700 machine internally to
//                  increase speed through use of internal RAM and provide virtual expansion drivers.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2024 v1.0 - Initial write of the z80 struct.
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

#ifndef MZ700_H
#define MZ700_H

#include "drivers/Sharp/MZ.h"
#include "drivers/Sharp/WD1773.h"
#include "drivers/Sharp/QDDrive.h"

// Constants.

// Saved memioPtr entry for DRAM/MMIO switching.
// On real hardware, virtual devices (RFS etc.) at 0xE800-0xEFFF are not on the bus when DRAM is
// selected. We save and NULL their memioPtr entries on E1, restore on E3/E4.
#define MZ700_MAX_SAVED_MEMIO 32
#ifndef SAVED_MEMIO_ENTRY_DEFINED
#define SAVED_MEMIO_ENTRY_DEFINED
typedef struct
{
    uint16_t addr;
    t_MemoryFunc func;
} t_savedMemioEntry;
#endif

// Struct for controlling the virtual MZ700 state.
typedef struct
{
    uint8_t regCtrl;                                        // Control register.
    bool loDRAMen;                                          // Lower bank 0000:0FFF DRAM enabled, else monitor.
    bool hiDRAMen;                                          // Higher bank D000:FFFF DRAM enabled, else memory mapped I/O.
    bool inhibit;                                           // Inhibit access to upper 12K address range.
    uint32_t upmembankPtr[MZ700_UPPERMEM_BLOCKS];           // 12K mirror pointers for bank switching.
    t_savedMemioEntry upMemio[MZ700_MAX_SAVED_MEMIO];       // Saved memioPtr entries for DRAM switching.
    uint8_t upMemioCount;                                   // Number of saved memioPtr entries.
} t_MZ700Ctrl;

// Private prototypes.
void MZ700_readFileData(void *ctx, void *cfg, int filepos, char *buf, int len);
void MZ700_readROMData(void *ctx, void *cfg, char *buf, int len);
uint8_t MZ700_IO_MemoryBankPorts(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ700_IO_SIO_NotPresent(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ700_IO_PIT(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ700_IO_Debug(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ700_PollCB(t_Z80CPU *cpu);
uint8_t MZ700_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);
uint8_t MZ700_Init(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, t_drvConfig *config, const char *ifName);

#endif  // MZ700_H
