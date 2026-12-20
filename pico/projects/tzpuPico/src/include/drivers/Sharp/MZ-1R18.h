/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ-1R18.h
// Created:         Sep 2024
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - MZ-1R18 64K S-RAM Board
//                  This file contains setup and driver to mimic an MZ-1R18 S-RAM Board.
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

#ifndef MZ1R18_H
#define MZ1R18_H

// Constants.
#define MZ1R18_DEFAULT_BASE  0xEA   // Default I/O base port (base+0 = Data, base+1 = Control).

// Struct for the MZ-1R18 Ram File Board.
typedef struct
{
    uint32_t *ramFileMem;  // 64K RamFile memory.
    uint16_t ramFileAddr;  // Address pointer of the MZ-1R18 64K Ram File Board memory.
} t_MZ1R18;

// Public prototypes.
uint8_t MZ1R18_Init(t_Z80CPU *cpu, t_drvIFConfig *config);
uint8_t MZ1R18_Reset(t_Z80CPU *cpu);
uint8_t MZ1R18_PollCB(t_Z80CPU *cpu);
uint8_t MZ1R18_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);
uint8_t MZ1R18_DataReg(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ1R18_CtrlReg(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);

#endif  // MZ1R18_H
