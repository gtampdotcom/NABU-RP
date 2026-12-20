/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuNes.h
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - NES cartridges
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUNES_H
#define NABUNES_H

#include "Z80CPU.h"

// The mapper's number, -1 if it is no NES file.
int  NabuNes_Mapper(const uint8_t *rom, uint32_t size);
bool NabuNes_Supported(const uint8_t *rom, uint32_t size);

// Become a NES. work: 48K of RAM. The F18A's VRAM must be all zeros.
void NabuNes_Start(t_Z80CPU *cpu, uint8_t *rom, uint32_t size, uint8_t *work);

// No bus access here: the F18A is restored by NabuF18A_Restore later.
void NabuNes_Stop(t_Z80CPU *cpu);

// The next scan line.
void NabuNes_Line(t_Z80CPU *cpu);

#ifdef NABU_HOST
// PC build (mame/picoz80fw.c): a picture was made.
void NabuHost_NesFrame(void);
#else
// A line, at the speed it should have.
void NabuNes_Run(t_Z80CPU *cpu);
#endif

#endif  // NABUNES_H
