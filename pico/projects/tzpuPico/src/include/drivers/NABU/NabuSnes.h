/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuSnes.h
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - SNES cartridges, with an F18A and the AY (NabuSnes.c)
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUSNES_H
#define NABUSNES_H

#include "Z80CPU.h"

#define NSNES_CART_MAX      0x400200        // 4M (the PSRAM banks from NABU_MSX_CART_BANK), and a copier's header.
#define NSNES_SAVE_LEN      256             // The save's name, NabuSnes_Start finds it at NMSX_BIOS: the menu puts it there.
#define NSNES_WRAM_BANK     89              // Its 128K of RAM: PSRAM banks 89-90, an MSX2's otherwise (NabuPC.h).
#define NSNES_ARAM_BANK     91              // The sound CPU's 64K.

// Can it run? If not, why: "Needs the DSP-1 chip" and the like. NULL: it can.
const char *NabuSnes_Why(const uint8_t *rom, uint32_t size);
bool NabuSnes_Supported(const uint8_t *rom, uint32_t size);

// Become a SNES. work: 32K of RAM, for the cartridge's.
void NabuSnes_Start(t_Z80CPU *cpu, uint8_t *rom, uint32_t size, uint8_t *work);

// No bus access here: the F18A is restored by NabuF18A_Restore later.
void NabuSnes_Stop(t_Z80CPU *cpu);

// The next line of the F18A's.
void NabuSnes_Line(t_Z80CPU *cpu);

#ifdef NABU_HOST
// PC build (mame/picoz80snes.c): a picture was made.
void NabuHost_SnesFrame(const char *state);
void NabuHost_Core0(void);                  // Core 0 runs while a job is waited for.
#else
// A line, at the speed it should have.
void NabuSnes_Run(t_Z80CPU *cpu);
#endif

#endif  // NABUSNES_H
