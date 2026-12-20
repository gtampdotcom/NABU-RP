/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuVec.h
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - Vectrex cartridges
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUVEC_H
#define NABUVEC_H

#include "Z80CPU.h"

#define NVEC_BIOS_SIZE      0x2000

// Is it a cartridge, or the system ROM?
bool NabuVec_Supported(const uint8_t *rom, uint32_t size);

// The system ROM: it has a game, and needs no other.
bool NabuVec_IsSystem(const uint8_t *rom, uint32_t size);

// Become a Vectrex. The VRAM must be all zeros.
void NabuVec_Start(t_Z80CPU *cpu, const uint8_t *bios, const uint8_t *rom, uint32_t size);
void NabuVec_Stop(t_Z80CPU *cpu);

// A line of a TV's time.
void NabuVec_Line(t_Z80CPU *cpu);

#ifdef NABU_HOST
// PC build (mame/picoz80fw.c): a picture was drawn.
void NabuHost_VecFrame(int vectors, int text);
#else
// A line, at the speed it should have.
void NabuVec_Run(t_Z80CPU *cpu);
#endif

#endif  // NABUVEC_H
