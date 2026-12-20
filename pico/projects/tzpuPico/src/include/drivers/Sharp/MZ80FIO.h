/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ80FIO.h
// Created:         Jun 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - MZ-80FIO Floppy Disk Interface
//                  Setup and driver to mimic the Sharp MZ-80FD / MZ-80FIO floppy disk interface for
//                  the MZ-80K/C/1200. Uses the Toshiba T3444M FDC (NOT the WD17xx) with its driver
//                  ROM (FDIF.ROM) mapped at 0xF000-0xF3FF and register ports at 0xF8-0xFB.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Jun 2026 v1.0 - Initial write based on MZ80AFI, using the T3444M FDC.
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

#ifndef MZ80FIO_H
#define MZ80FIO_H

#include "drivers/Sharp/T3444M.h"

// Constants.
#define MAX_MZ80FIO_DISK_DRIVES 4  // Maximum number of Disk Drives attached to the MZ-80FIO board (T3444M supports 4).

enum t_MZ80FIODiskCtrl
{
    MZ80FIO_FDC_NO_FILE = 0,          // No file defined as disk image.
    MZ80FIO_FDC_FILE_NOT_LOADED = 1,  // File has not been loaded into RAM.
};

// Struct for the MZ-80FIO Floppy Disk Interface with ROM.
typedef struct
{
    t_T3444M fdc;                                // T3444M FDC controller instance.
    uint8_t *disk;                               // Disk drive images in RAM.
    char    *diskName[MAX_MZ80FIO_DISK_DRIVES];  // Filename of the disk on the ESP32 SD card.
    enum t_MZ80FIODiskCtrl diskctl;              // Disk control.
} t_MZ80FIO;

// Public prototypes.
uint8_t MZ80FIO_Init(t_Z80CPU *cpu, t_drvIFConfig *config);
uint8_t MZ80FIO_Reset(t_Z80CPU *cpu);
uint8_t MZ80FIO_PollCB(t_Z80CPU *cpu);
uint8_t MZ80FIO_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);
uint8_t MZ80FIO_IO_Port(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);

#endif  // MZ80FIO_H
