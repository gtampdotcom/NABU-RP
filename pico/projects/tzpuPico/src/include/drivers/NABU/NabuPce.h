/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuPce.h
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - PC Engine and TurboGrafx-16 HuCards
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUPCE_H
#define NABUPCE_H

#include "Z80CPU.h"

// The biggest: Street Fighter II'.
#define NPCE_CARD_MAX       0x280000

// Is it a HuCard? Its size tells, and its reset vector. A header, and the other order of the bits that American
// cards have, are seen to when it starts.
bool NabuPce_Supported(const uint8_t *rom, uint32_t size);

// Become a PC Engine. work: 48K of RAM. The F18A's VRAM must be all zeros.
void NabuPce_Start(t_Z80CPU *cpu, uint8_t *rom, uint32_t size, uint8_t *work);

// No bus access here: the F18A is restored by NabuF18A_Restore later.
void NabuPce_Stop(t_Z80CPU *cpu);

// The next scan line.
void NabuPce_Line(t_Z80CPU *cpu);

#ifdef NABU_HOST
// PC build (mame/picoz80fw.c): a picture was made.
void NabuHost_PicFrame(const char *state);
#else
// A line, at the speed it should have.
void NabuPce_Run(t_Z80CPU *cpu);
#endif

#endif  // NABUPCE_H
