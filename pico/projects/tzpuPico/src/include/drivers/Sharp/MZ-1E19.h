/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ-1E19.h
// Created:         Sep 2024
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - MZ-1E19 QD Drive Controller
//                  This file contains setup and driver to mimic an MZ-1E19 QD Drive Controller.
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

#ifndef MZ1E19_H
#define MZ1E19_H

#include "drivers/Sharp/QDDrive.h"

// Constants.
#define MAX_MZ1E19_DISK_DRIVES 2  // Maximum number of Quick Disk Drives attached to the MZ1E14/MZ1E19 board.

enum t_MZ1E19DiskCtrl
{
    MZ1E19_QD_NO_FILE = 0,          // No file defined as disk image.
    MZ1E19_QD_FILE_NOT_LOADED = 1,  // File has not been loaded into RAM.
};

// Struct for the MZ-1E14 QD Interface for MZ-700 and MZ-1E19 ROM-less QD Interface.
typedef struct
{
    bool stub;                               // Stub before virtual interface written.
    t_QdDrive qd;                            // Quick Disk SIO Controller instance.
    uint8_t *disk;                           // Disk drive images in RAM.
    char *diskName[MAX_MZ1E19_DISK_DRIVES];  // Filename of the disk on the ESP32 SD card.
    enum t_MZ1E19DiskCtrl diskctl;           // Disk control.
} t_MZ1E19;

// Public prototypes.
uint8_t MZ1E19_Init(t_Z80CPU *cpu, t_drvIFConfig *config);
uint8_t MZ1E19_Reset(t_Z80CPU *cpu);
uint8_t MZ1E19_PollCB(t_Z80CPU *cpu);
uint8_t MZ1E19_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);
uint8_t MZ1E19_IO_QD(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);

#endif  // MZ1E19_H
