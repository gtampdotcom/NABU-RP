/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            BBCSCSI.h
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - virtual Acorn SCSI host adapter (1 MHz bus, FRED $FC40-$FC43)
//                  serving ADFS Winchester images from the SD card. The BBC-B persona's BBC-SCSI
//                  interface; see BBCSCSI.c for the model.
// Credits:         Register and command model after the Acorn SCSI host adapter / Adaptec ACB-4000
//                  as ADFS 1.30/1.50 drive them (and BeebEm's hard disc emulation, the de facto
//                  reference for the scsiN.dat / scsiN.dsc image convention).
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write.
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////
// This source file is free software: you can redistribute it and/or modify it under the terms of the
// GNU General Public License as published by the Free Software Foundation, either version 3 of the
// License, or (at your option) any later version.
//
// This source file is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without
// even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General
// Public License for more details.
//
// You should have received a copy of the GNU General Public License along with this program. If not,
// see <http://www.gnu.org/licenses/>.
/////////////////////////////////////////////////////////////////////////////////////////////////////////
#ifndef BBCSCSI_H
#define BBCSCSI_H

#define BBCSCSI_DRIVES   4          // LUNs 0-3 = ADFS drives :0-:3.

// Configuration (from the persona's "if" entry) - before BBCSCSI_Init.
void    BBCSCSI_SetConfig(uint8_t enable, uint32_t cacheKB);
void    BBCSCSI_SetChip(uint8_t ide);         // 0 = Acorn SCSI host adapter ($FC40-$FC43), 1 = 8-bit IDE task file ($FC40-$FC47, JGH / RetroClinic).
void    BBCSCSI_SetDrive(uint8_t lun, const char *file, uint8_t readOnly);

void    BBCSCSI_Init(t_M6502CPU *cpu);        // cache from the PSRAM arena, register overlay; images sized once the SD link is up.
void    BBCSCSI_Remap(t_M6502CPU *cpu);       // reinstall the FUNC entries (the host window was rebuilt).
void    BBCSCSI_FastTick(t_M6502CPU *cpu);    // sub-ms service: response drain, pending transfers, flush (RAM-resident).
void    BBCSCSI_Poll(t_M6502CPU *cpu);        // reporting and the Core 0 job posts (top-level stack).
void    BBCSCSI_HostReset(t_M6502CPU *cpu);   // /RES: the adapter returns to bus free; the cache is kept.
void    BBCSCSI_ChangeDrive(t_M6502CPU *cpu, int lun, const char *file);   // web GUI: swap the image of drive :lun ("" = empty); flushes, remounts. Core 0 with the 6502 held.
void    BBCSCSI_SetReal(t_M6502CPU *cpu, uint8_t real);                    // web GUI: 1 = real passthrough (the window is the host's own hardware), 0 = virtual.
uint8_t BBCSCSI_Real(void);
uint8_t BBCSCSI_RamCount(void);                // RAM discs ("ram:<size>[:<persist>]") mounted.
int     BBCSCSI_RamSave(void);                 // write the changed RAM discs with a persist path to the SD card (Core 0, 6502 held).
uint8_t BBCSCSI_RamCount(void);                // RAM discs ("ram:<size>[:<persist>]") mounted.
int     BBCSCSI_RamSave(void);                 // write the changed RAM discs with a persist path to the SD card (Core 0, 6502 held).
uint8_t BBCSCSI_Enabled(void);
void    BBCSCSI_DbgStatus(void);
void    BBCSCSI_DbgTrace(int on);
void    BBCSCSI_DbgDump(uint8_t lun, uint32_t lba);   // bbc scsi dump <drive> <sector>: the sector as the ROM reads it (+ the ADFS map check for 0/1).

#endif // BBCSCSI_H
