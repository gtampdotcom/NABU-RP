/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuDoom.h
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - Doom, from a WAD on the SD card, with an F18A or a PICO9918 (NabuDoom.c)
//
//                  The engine is doomgeneric (drivers/NABU/doom), Chocolate Doom's: (c) 1993-1996 id Software,
//                  Inc., (c) 2005-2014 Simon Howard and others, GNU GPL 2 or later.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUDOOM_H
#define NABUDOOM_H

#include "Z80CPU.h"
#include "drivers/NABU/NabuPC.h"

// PSRAM: all from the MSX cartridge's banks to the end, the zone and what the engine allocates.
#define NDOOM_BANK          NABU_MSX_CART_BANK
#define NDOOM_BANKS         (MEMORY_PAGE_BANKS - NDOOM_BANK)
#define NDOOM_MEM(cpu)      (&(cpu)->_z80PSRAM->RAM[NDOOM_BANK * MEMORY_PAGE_SIZE])

// Is it a WAD, which the menu starts it by?
bool NabuDoom_IsGame(const char *name);

// Become it. path: the WAD on the SD card (the menu leaves it at the cartridge's place).
void NabuDoom_Start(t_Z80CPU *cpu, const char *path);
void NabuDoom_Stop(t_Z80CPU *cpu);

// The next scan line.
void NabuDoom_Line(t_Z80CPU *cpu);

#ifdef NABU_HOST
// PC build (mame/picoz80doom.c): a picture was made.
void NabuHost_DoomFrame(void);
void NabuHost_DoomReset(void);
// PC build (mame/picoz80fw.c): what Core 0 has to do, done now.
void NabuHost_Core0(void);
#else
// A line, at the speed it should have.
void NabuDoom_Run(t_Z80CPU *cpu);
#endif

#endif  // NABUDOOM_H
