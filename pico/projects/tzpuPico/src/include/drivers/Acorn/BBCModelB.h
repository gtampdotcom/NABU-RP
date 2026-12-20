/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            BBCModelB.h
// Created:         Sep 2026
// Author(s):       Philip Smart
// Description:     Acorn BBC Model B persona driver - public interface.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Sep 2026 v1.0 - Initial write.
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
#ifndef BBCMODELB_H
#define BBCMODELB_H

#ifdef __cplusplus
extern "C" {
#endif

uint8_t *BBCModelB_Init(t_M6502CPU *cpu, t_drvROMConfig *config);
void     BBCModelB_Tuning(t_M6502CPU *cpu);
void     BBCModelB_SetModelARam(t_M6502CPU *cpu, uint8_t enable);
void     BBCModelB_SetSocket(uint8_t socket, uint8_t ram, const char *file, uint32_t fileofs, uint8_t persist);
void     BBCModelB_SetPersistMode(uint8_t mode);
void     BBCModelB_SetOsSocket(const char *file);
void     BBCModelB_SetOsFileOfs(uint32_t ofs);
void     BBCModelB_SetMasterMode(uint8_t enable);
void     BBCModelB_SetHostMaster(uint8_t on);   // real Master 128 host: Master model, hardware-provided (no LYNNE/HAZEL/ANDY/ACCCON/CMOS emulation).
uint8_t  BBCModelB_HostMaster(void);
void     BBCModelB_SetCmosMode(uint8_t mode);   // "cmos": 0 = the host's own chip, 1 = virtual (the System VIA tap), 0xFF = auto (virtual on a Model B in Master mode).
uint8_t  BBCModelB_CmosVirtual(void);           // the tap is installed (virtual CMOS/RTC).
void     BBCMaster_Tuning(t_M6502CPU *cpu);      // bus tuning for the Master host (remap-aware shadow ranges).
void     BBCModelB_DbgSteer(int on);             // dbgsh 'bbc steer on|off' (Master host: steered windows vs static exclusions).
uint8_t  BBCModelB_MasterMode(void);     // 1 = Master 128 persona (CMOS/RTC on the System VIA, $FE18 is the ADC, not the station links).
void     BBCModelB_PageWrite(t_M6502CPU *cpu, uint16_t addr, uint8_t data);

#ifdef __cplusplus
}
#endif

// dbgsh 'bbc' forensics (see BBCModelB.c tail).
uint8_t        BBCModelB_DbgMaster(void);
uint8_t        BBCModelB_DbgAccCon(void);
uint8_t        BBCModelB_DbgRomsel(void);
const uint8_t *BBCModelB_DbgCmos(void);
uint8_t        BBCModelB_DbgAliasMask(int set);
uint8_t        BBCModelB_DbgSocket(uint32_t skt, int set);
void           BBCModelB_DbgCmosDefaults(void);
void           BBCModelB_DbgCmosInfo(char *buf, size_t len);   // 'bbc cmos': mode, clock, learn state.
uint8_t        BBCModelB_DbgCmosLearn(void);                   // 'bbc cmos learn': copy the host's chip again (real Master).
// Web GUI "Master CMOS" page (Core 0 callers - main.c reverse commands; see BBCModelB.c "WEB GUI").
void           BBCModelB_WebCmosInfo(int32_t *mode, int32_t *clockSrc, uint32_t *epoch, int32_t *learned, uint8_t *regs64);   // INF hook.
void           BBCModelB_WebCmosWrite(const uint8_t *settings50);   // CMW: the 50 settings bytes (regs 14-63).
void           BBCModelB_WebCmosDefaults(void);                      // CMD: the factory set.
uint8_t        BBCModelB_WebCmosClock(uint32_t epoch);               // CMC: set the clock (local epoch), 0 = re-sync from the ESP32 now (0 = it has no clock); waits for the poll to apply.
uint8_t        BBCModelB_WebCmosChip(t_M6502CPU *cpu, uint8_t toChip);   // CMI (0) / CME (1): copy the 50 bytes from / to the host's own chip - the 6502 must be HELD; 0 = no chip here.
void           BBCModelB_DbgOsCheck(t_M6502CPU *cpu);
uint32_t       BBCModelB_DbgTstToggles(void);
void           BBCModelB_SetPresetDiscRoms(uint8_t on);

#endif
