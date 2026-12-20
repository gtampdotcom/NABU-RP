/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuGb.h
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - Game Boy cartridges
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUGB_H
#define NABUGB_H

#include "Z80CPU.h"

#define NGB_CART_MAX        0x400000        // 4M, as NMSX2_CART_MAX: the PSRAM banks from NABU_MSX_CART_BANK.
#define NGB_SAVE_LEN        256             // The save's name, NabuGb_Start finds it at NMSX_BIOS: the menu puts it there.

// Can it run? If not, why: "Cartridge type 22 unsupported" and the like. NULL: it can.
const char *NabuGb_Why(const uint8_t *rom, uint32_t size);
bool NabuGb_Supported(const uint8_t *rom, uint32_t size);

// Become a Game Boy. work: 48K of RAM, for the cartridge's.
void NabuGb_Start(t_Z80CPU *cpu, uint8_t *rom, uint32_t size, uint8_t *work);

// No bus access here: the F18A is restored by NabuF18A_Restore later.
void NabuGb_Stop(t_Z80CPU *cpu);

// The next line of the F18A's.
void NabuGb_Line(t_Z80CPU *cpu);

#ifdef NABU_HOST
// PC build (mame/picoz80gb.c): a picture was made.
void NabuHost_GbFrame(const char *state);
void NabuHost_Core0(void);                  // Core 0 runs while a job is waited for.
#else
// A line, at the speed it should have.
void NabuGb_Run(t_Z80CPU *cpu);
#endif

#endif  // NABUGB_H
