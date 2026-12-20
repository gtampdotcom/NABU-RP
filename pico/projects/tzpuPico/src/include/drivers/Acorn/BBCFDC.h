/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            BBCFDC.h
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     Virtual floppy controller for the BBC persona (Intel 8271 or WD1770, selectable) -
//                  public API. See BBCFDC.c for the design.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write.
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
#ifndef BBCFDC_H
#define BBCFDC_H

#define BBCFDC_DRIVES 2

// Controller chip and the board it sits on (register decode + drive-control latch layout).
#define BBCFDC_CHIP_8271   0     // Model B native: $FE80-$FE87 (mirrored to $FE9F), INT -> NMI.
#define BBCFDC_CHIP_1770   1     // WD1770 on a board with a drive-control latch, INTRQ|DRQ -> NMI.
#define BBCFDC_BOARD_ACORN  0    // Acorn 1770 upgrade for the Model B: latch $FE80, chip $FE84-$FE87.
#define BBCFDC_BOARD_MASTER 1    // Master 128 on-board: latch $FE24, chip $FE28-$FE2B (mirrored to $FE2F).
#define BBCFDC_BOARD_WATFORD 2   // Watford Electronics 1770 board: latch $FE80 (b0 density 1 = single, b1 side, b2 drive number), chip $FE84-$FE87.
void BBCFDC_SetChip(uint8_t chip, uint8_t board);

// Config capture (called during JSON parse, before init). Per drive: side A image ("dsk/x.ssd",
// "dsk/x.dsd" = both sides, "mmb/BEEB.MMB:<disc>") and an optional side B image (a second
// single-sided file making the drive two-sided). NULL/empty = none.
void BBCFDC_SetConfig(uint8_t enable, const char *d0a, const char *d0b, const char *d1a, const char *d1b);
// Image kind per slot (same order). 0 = auto (by extension and size). Call after SetConfig.
#define BBCFDC_KIND_AUTO 0
#define BBCFDC_KIND_SSD  1       // DFS single density, one side (10 x 256, FM).
#define BBCFDC_KIND_DSD  2       // DFS single density, both sides in the file, interleaved per track.
#define BBCFDC_KIND_MMB  3       // a DFS disc inside an MMB bundle (file:<disc>).
#define BBCFDC_KIND_ADF  4       // ADFS S/M (one side) or L stored side-after-side; 16 x 256, MFM.
#define BBCFDC_KIND_ADL  5       // ADFS L, both sides interleaved per track; 16 x 256, MFM.
#define BBCFDC_KIND_DDS  6       // double-density DFS (DDFS/DDOS), one side; 16 or 18 x 256 by size, MFM.
#define BBCFDC_KIND_DDD  7       // double-density DFS, both sides interleaved; 16 or 18 x 256 by size, MFM.
#define BBCFDC_KIND_MAX  7
void BBCFDC_SetConfigKinds(const uint8_t kinds[4]);
void BBCFDC_SetSpeed(uint8_t speed);    // 0 = unthrottled (default), 1 = mechanical seek/rotation timing.

// Lifecycle - called by BBCModelB (the owning persona driver).
void BBCFDC_Init(t_M6502CPU *cpu);      // build the register-window overlay (probes image sizes: Core 0).
void BBCFDC_Remap(t_M6502CPU *cpu);     // reinstall the FUNC entries (after a TST restore rebuilt $FE00-$FEFF).
void BBCFDC_FastTick(t_M6502CPU *cpu);  // sub-ms service: response drain, deferred byte/flush work (RAM-resident).
void BBCFDC_Poll(t_M6502CPU *cpu);      // reporting (top-level stack - the only place that may print).
void BBCFDC_HostReset(t_M6502CPU *cpu); // /RES: the controller is on the host's reset line - abandon any transfer.
uint8_t BBCFDC_Enabled(void);
uint8_t BBCFDC_MasterFdc(void);         // 1 = a virtual 1770 at the Master's $FE24/$FE28 is configured.

// Runtime disk change (web GUI "CHGD,<drive>,<file>[,<side>[,<kind>]]" / dbgsh) - called from Core 0
// with the 6502 held. side 0 = A, 1 = B; kind = BBCFDC_KIND_*; an empty file empties that side. Dirty
// blocks of the outgoing image are written synchronously.
void BBCFDC_ChangeDisk(t_M6502CPU *cpu, int drive, const char *file, int side, uint8_t kind);

// dbgsh 'bbc fdc' forensics.
// Device mode: the same controller engine (chip model + SD image media + PSRAM block cache) behind a
// catalogue device (devices.c "WD1770" / "I8271") on any 6502 board. No register window is overlaid,
// no board latch: drive select, side, density and reset arrive as netlist pins through
// BBCFDC_DeviceSelect(), and INTRQ/DRQ (1770) or INT (8271) leave as pin LEVELS through lineHook
// (line 0 = INTRQ/INT, 1 = DRQ). Call after BBCFDC_SetChip/SetConfig, before BBCFDC_Init.
#define BBCFDC_LINE_INT 0
#define BBCFDC_LINE_DRQ 1
void    BBCFDC_DeviceAttach(void (*lineHook)(void *ctx, uint8_t line, bool level), void *ctx);
uint8_t BBCFDC_DeviceAccess(t_M6502CPU *cpu, bool read, uint8_t reg, uint8_t data);   // reg = 0..3 (1770) / 0..7 (8271).
void    BBCFDC_DeviceSelect(uint8_t drive, uint8_t side, uint8_t mfm, uint8_t resetAsserted);
uint8_t BBCFDC_DeviceMode(void);
void BBCFDC_DbgStatus(void);
// RAM discs ("ram:<size>[:<persist path>]" in a drive slot): how many are mounted, and write those with a
// persist path back to the SD card (Core 0, the 6502 held; returns the number written). Called from the
// web GUI / debug shell "save" and before a config apply.
uint8_t BBCFDC_RamCount(void);
int     BBCFDC_RamSave(void);
void BBCFDC_DbgTrace(int on);

#endif // BBCFDC_H
