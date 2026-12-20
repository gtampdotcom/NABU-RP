/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            Dragon.h
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     6809 CPU DRIVER - Dragon 32 / Dragon 64 persona (pico6809) and its virtual devices:
//                  the DragonDOS controller (WD2797 + drive latch + DOS ROM, DragonDOS.c) and the
//                  cassette (.cas play/record on PIA1, DragonCMT.c). See docs/PICO6809_DESIGN.md
//                  section 9, "Phase 7".
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write (phase 7 of the pico6809 plan).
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
#ifndef DRAGON_H
#define DRAGON_H

#include <stddef.h>
#include "M6809CPU.h"
#include "cJSON.h"

#define DRAGON_MODEL_32         32
#define DRAGON_MODEL_64         64

#define DRAGON_DOS_DRIVES       4
#define DRAGON_CMT_QUEUE        8

// Host E clock of a Dragon at the SAM's normal rate (14.31818MHz / 16). Every virtual device times
// itself in these E cycles (the core's cycle counter), so a device behaves the same whether the core
// runs at host speed (physical) or faster (virtual).
#define DRAGON_E_HZ             894886u

// PSRAM pool layout (offsets into cpu->_PSRAM->RAM[]). The Dragon owns the whole 4MB pool.
#define DRAGON_PS_RAM           0x000000u     // bank 0: the 64K of Dragon RAM (virtual mode).
#define DRAGON_PS_ROMA          0x010000u     // bank 1: BASIC ROM A ($8000, Dragon 32 / 64 "32K mode").
#define DRAGON_PS_ROMB          0x014000u     //         BASIC ROM B (Dragon 64 "64K mode", PIA1 PB2 low).
#define DRAGON_PS_DOS           0x018000u     //         DragonDOS ROM (8K at $C000, mirrored to $FEFF).
#define DRAGON_PS_DISK0         0x080000u     // banks 8..55: one 768K disc image per drive.
#define DRAGON_PS_DISK_SIZE     0x0C0000u
#define DRAGON_PS_CMT_PLAY      0x380000u     // banks 56..59: the tape being played (256K).
#define DRAGON_PS_CMT_REC       0x3C0000u     // banks 60..63: the recording (256K).
#define DRAGON_PS_CMT_SIZE      0x040000u

// Persona entry points (the virtualFuncMap / config columns of M6809CPU.c).
uint8_t *Dragon_Init(t_M6809CPU *cpu, t_drvROMConfig *config);
bool     Dragon_Config(t_M6809CPU *cpu, cJSON *driver);
uint8_t  Dragon_Poll(t_M6809CPU *cpu);

// Shared by the persona and its devices (all Core 1 unless marked).
uint64_t DragonNow(void);                     // E cycles since boot (64-bit extension of the core counter).
void     DragonFirqUpdate(void);              // recompute the soft FIRQ (PIA1 CB1 flag AND CRB bit 0).
void     DragonCartLine(bool level);          // the cartridge CART line (PIA1 CB1) - DRQ of the DOS.
void     DragonNmiLine(bool level);           // the cartridge NMI line - INTRQ of the DOS.

// DragonDOS controller (DragonDOS.c).
#define  DOS_PART_FDC  0x01                       // DRAGONFDC: the WD2797 + latch at $FF40, drives 1-4.
#define  DOS_PART_CART 0x02                       // DRAGONCART: the cartridge ROM at $C000.
void     DragonDOS_ConfigReset(void);             // every persona parse starts from no controller / no slot.
bool     DragonDOS_Config(cJSON *ifObj, uint8_t parts);   // DRAGONDOS = DOS_PART_FDC | DOS_PART_CART.
bool     DragonDOS_RomMapped(void);               // a ROM is in the virtual cartridge slot.
void     DragonDOS_Init(t_M6809CPU *cpu);
void     DragonDOS_Reset(void);
void     DragonDOS_Poll(t_M6809CPU *cpu);
bool     DragonDOS_Enabled(void);
bool     DragonDOS_Configured(void);              // the DRAGONDOS interface is in the persona (ROM loaded or not).
bool     DragonDOS_ChangeCart(t_M6809CPU *cpu, const char *file);   // web GUI Cartridge menu; Core 0, 6809 held.
void     DragonDOS_Status(void);

// Cassette (DragonCMT.c).
bool     DragonCMT_Config(cJSON *ifObj);
void     DragonCMT_Init(t_M6809CPU *cpu);
void     DragonCMT_Reset(void);
void     DragonCMT_Poll(t_M6809CPU *cpu);
bool     DragonCMT_Enabled(void);
uint8_t  DragonCMT_ReadBit(uint8_t hostByte);  // PIA1 PA read: bit 0 replaced while a tape plays.
void     DragonCMT_Motor(bool on);            // PIA1 CA2.
void     DragonCMT_Dac(uint8_t value);        // PIA1 PA write with the data register selected.
void     DragonCMT_Status(void);
void     DragonCMT_GetQueueString(char *buf, size_t len);   // web GUI cassette menu (INF payload).
void     DragonCMT_QueueChange(const char *param);         // "A:<file>" / "D:<idx>" / "S:<idx>" / "M:<n>"; Core 0, 6809 held.

#endif  // DRAGON_H
