/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuTi.h
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - TI-99/4A
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUTI_H
#define NABUTI_H

#include "Z80CPU.h"

// Is it a TI-99/4A file: .ctg anywhere; in a folder ti-99 (and the like) also .zip .bin .c .d .g.
bool NabuTi_IsFile(const char *path, bool tiFolder);

// The cartridge in path, and the console's ROMs (994arom.bin and 994agrom.bin, or ti-994a.ctg, in the game's
// folder or one above it, startDir or the card's root), made into one image in the PSRAM for NabuTi_Start.
// NULL: done, else why not. Uses no RAM but the PSRAM: the plugin is not loaded yet.
const char *NabuTi_Load(t_Z80CPU *cpu, const char *path, const char *startDir);

// Become a TI-99/4A, with what NabuTi_Load made.
void NabuTi_Start(t_Z80CPU *cpu);
void NabuTi_Stop(t_Z80CPU *cpu);

// A line of a TV's time.
void NabuTi_Line(t_Z80CPU *cpu);

#ifdef NABU_HOST
// PC build (mame/picoz80ti.c): a frame went by.
void NabuHost_TiFrame(void);
#else
// A line, at the speed it should have.
void NabuTi_Run(t_Z80CPU *cpu);
#endif

#endif  // NABUTI_H
