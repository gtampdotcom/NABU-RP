/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            EinsteinTC01.h
// Created:         Jun 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Tatung Einstein TC-01 Persona
//
//                  The Tatung Einstein TC-01 is a Z80A-based home computer.
//                  Z80A at 4MHz, WD1770 FDC, AY-3-8910 PSG, TMS9129 VDP.
//
//                  Memory: 64KB RAM + 8KB ROM (X-TAL MOS) switchable at 0x0000-0x1FFF.
//                  FDC:    WD1770 at ports 0x18-0x1B, drive select at port 0x23.
//                  ROM toggle: Port 0x24 (any access toggles ROM/RAM for bank1).
//
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef EINSTEINC01_H
#define EINSTEINC01_H

#include "Z80CPU.h"

// I/O port addresses.
#define EINSTEIN_IO_PSG_ADDR    0x02    // AY-3-8910 register select (W) / data read (R).
#define EINSTEIN_IO_PSG_DATA    0x03    // AY-3-8910 data write (W).
#define EINSTEIN_IO_VDP_DATA    0x08    // TMS9129 VRAM data (R/W).
#define EINSTEIN_IO_VDP_CTRL    0x09    // TMS9129 register/status (R/W).
#define EINSTEIN_IO_FDC_CMD     0x18    // WD1770 command/status.
#define EINSTEIN_IO_FDC_TRACK   0x19    // WD1770 track register.
#define EINSTEIN_IO_FDC_SECTOR  0x1A    // WD1770 sector register.
#define EINSTEIN_IO_FDC_DATA    0x1B    // WD1770 data register.
#define EINSTEIN_IO_KEYBOARD    0x20    // Keyboard data + status (R), interrupt mask (W).
#define EINSTEIN_IO_ADC_MASK    0x21    // ADC interrupt mask (W).
#define EINSTEIN_IO_DRIVESEL    0x23    // Drive select (bits 0-3) + side (bit 4) (W).
#define EINSTEIN_IO_ROMTOGGLE   0x24    // ROM/RAM toggle (any R/W toggles state).
#define EINSTEIN_IO_FIRE_MASK   0x25    // Fire button interrupt mask (W).
#define EINSTEIN_IO_CTC_BASE    0x28    // Z80 CTC channels 0-3 (0x28-0x2B).
#define EINSTEIN_IO_PIO_BASE    0x30    // Z80 PIO ports A/B (0x30-0x33).

// Memory layout.
#define EINSTEIN_ROM_SIZE       0x2000  // 8KB MOS ROM at 0x0000-0x1FFF.
#define EINSTEIN_RAM_SIZE       0x10000 // 64KB RAM.
#define EINSTEIN_RAM_BANK       0       // PSRAM bank for Z80 RAM (64KB).
#define EINSTEIN_ROM_BANK       1       // PSRAM bank for ROM mirror (separate from RAM).

// Maximum floppy drives.
#define EINSTEIN_MAX_DRIVES     2

// Disk geometry (40 tracks, 10 sectors/track, 512 bytes/sector).
#define EINSTEIN_DISK_CYLS      40
#define EINSTEIN_DISK_HEADS     1
#define EINSTEIN_DISK_SPT       10
#define EINSTEIN_DISK_SECSZ     512

// Disk image buffer size — accommodates 200KB raw + DSK/D88 header overhead.
#define EINSTEIN_DISK_BUF_SIZE  (400 * 1024)

// Function pointer types for interface dispatch (same pattern as Sharp MZ).
typedef uint8_t (*t_EinsteinInitFunc)(t_Z80CPU *cpu, t_drvIFConfig *config);
typedef uint8_t (*t_EinsteinResetFunc)(t_Z80CPU *cpu);
typedef uint8_t (*t_EinsteinPollFunc)(t_Z80CPU *cpu);
typedef uint8_t (*t_EinsteinTaskFunc)(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);

typedef struct
{
    const char              *interfaceFuncName;
    bool                    active;
    t_EinsteinInitFunc      initFuncPtr;
    t_EinsteinResetFunc     resetFuncPtr;
    t_EinsteinPollFunc      pollFuncPtr;
    t_EinsteinTaskFunc      taskFuncPtr;
} t_EinsteinInterfaceFuncMap;

// Public API.
uint8_t EinsteinTC01_Init(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig,
                          t_drvConfig *config, const char *ifName);

#endif  // EINSTEINC01_H
