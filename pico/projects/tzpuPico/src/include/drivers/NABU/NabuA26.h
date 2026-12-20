/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuA26.h
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - Atari 2600 cartridges (NabuA26.c)
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUA26_H
#define NABUA26_H

#include "Z80CPU.h"

// Why it cannot be played (NULL: it can).
const char *NabuA26_Why(const uint8_t *rom, uint32_t size);
bool NabuA26_Supported(const uint8_t *rom, uint32_t size);

// work: 64K of PSRAM for the cartridge's RAM.
void NabuA26_Start(t_Z80CPU *cpu, const uint8_t *rom, uint32_t size, uint8_t *work);
void NabuA26_Stop(t_Z80CPU *cpu);

void NabuA26_Line(t_Z80CPU *cpu);

#ifdef NABU_HOST
void NabuHost_A26Frame(void);
#else
void NabuA26_Run(t_Z80CPU *cpu);
#endif

#endif  // NABUA26_H
