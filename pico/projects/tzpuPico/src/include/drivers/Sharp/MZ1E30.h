/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ1E30.h
// Created:         Jun 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - MZ-1E30 SASI HDD Interface
//                  This file contains setup and driver for the Sharp MZ-1E30 SASI hard disk interface.
//
//                  I/O ports:
//                    0xA4      : SASI data (commands/data write, status/data read)
//                    0xA5      : SASI control (write: SEL/RST/DMA/INT) / status (read: REQ/ACK/BSY/MSG/C_D/I_O)
//                    0xA8      : ROM upper address latch (write only, D6-D0 = A14-A8)
//                    0xA9      : ROM data read (read only, addr bus A7-A0 = lower address)
//
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef MZ1E30_H
#define MZ1E30_H

#include "drivers/Sharp/SASI.h"

// Constants.
#define MAX_MZ1E30_DISK_TARGETS  4   // Up to 4 SASI target disks.

enum t_MZ1E30DiskCtrl
{
    MZ1E30_HD_NO_FILE = 0,           // No file defined as disk image.
    MZ1E30_HD_FILE_NOT_LOADED = 1,   // File has not been loaded into RAM.
};

// Struct for the MZ-1E30 SASI HDD Interface.
// Note: Disk images are NOT loaded into RAM — sectors are read/written on demand
// via ESP32 SD card IPC (22MB+ per target is too large for 8MB PSRAM).
typedef struct
{
    t_SASI   sasi;                                           // SASI Bus Controller instance.
    char    *diskName[MAX_MZ1E30_DISK_TARGETS];              // Filename of each disk on ESP32 SD card.
    uint8_t *rom;                                            // ROM image buffer (32KB).
    char    *romName;                                        // ROM filename on ESP32 SD card.
    enum t_MZ1E30DiskCtrl diskctl;                           // Disk control state.
    bool     isPhysical;                                     // True if physical SASI (pass-through).
} t_MZ1E30;

// Public prototypes.
uint8_t MZ1E30_Init(t_Z80CPU *cpu, t_drvIFConfig *config);
uint8_t MZ1E30_Reset(t_Z80CPU *cpu);
uint8_t MZ1E30_PollCB(t_Z80CPU *cpu);
uint8_t MZ1E30_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);
uint8_t MZ1E30_IO_SASI(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
uint8_t MZ1E30_IO_ROM(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);

#endif  // MZ1E30_H
