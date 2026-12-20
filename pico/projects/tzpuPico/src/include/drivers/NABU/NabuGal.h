/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuGal.h
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - Galaga, the arcade game
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUGAL_H
#define NABUGAL_H

#include "Z80CPU.h"

// Is it a zip file?
bool NabuGal_Supported(const uint8_t *zip, uint32_t size);

// The set's files from a MAME set that is a zip to out, 64K. NULL: done, or else what is missing.
const char *NabuGal_Load(const uint8_t *zip, uint32_t size, uint8_t *out);

// Become it. set: from NabuGal_Load. The F18A's VRAM must be all zeros.
void NabuGal_Start(t_Z80CPU *cpu, const uint8_t *set);
void NabuGal_Stop(t_Z80CPU *cpu);

// The next scan line.
void NabuGal_Line(t_Z80CPU *cpu);

#ifdef NABU_HOST
// PC build (mame/picoz80gal.c): a picture was made.
void NabuHost_GalFrame(void);
#else
// A line, at the speed it should have.
void NabuGal_Run(t_Z80CPU *cpu);
#endif

#endif  // NABUGAL_H
