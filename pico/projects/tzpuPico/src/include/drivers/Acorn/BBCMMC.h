/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            BBCMMC.h
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     Virtual MMFS card (SD card over the User Port) for the BBC persona - public API.
//                  See BBCMMC.c for the design.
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
#ifndef BBCMMC_H
#define BBCMMC_H

// Config capture (called during JSON parse, before init).
void BBCMMC_SetConfig(uint8_t enable, const char *mmbFile, uint8_t format);   // format: 0 auto (by extension), 1 MMB file, 2 directory (FAT32 facade for MMFS2).

// Lifecycle - called by BBCModelB (the owning persona driver).
void BBCMMC_Init(t_M6502CPU *cpu);      // build the User VIA overlay + card.
void BBCMMC_Remap(t_M6502CPU *cpu);     // reinstall the FUNC entries (after a TST restore rebuilt $FE00-$FEFF).
void BBCMMC_FastTick(t_M6502CPU *cpu);  // sub-ms service: response drain + deferred flushes (RAM-resident).
void BBCMMC_Poll(t_M6502CPU *cpu);      // reporting (top-level stack - the only place that may print).
uint8_t BBCMMC_Enabled(void);
uint8_t *BBCMMC_ViaAccess(t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data);   // the card's User VIA handler, for a driver layered in front of it (the printer).

// dbgsh 'bbc mmc' forensics.
void BBCMMC_DbgStatus(void);
void BBCMMC_DbgClearStats(void);
void BBCMMC_DbgTrace(int on);
void BBCMMC_DbgRescan(void);            // directory mode: rebuild the catalogue.
void BBCMMC_DbgDir(const char *sub);     // directory mode: list the catalogue (8.3 view + SD names).

#endif // BBCMMC_H
