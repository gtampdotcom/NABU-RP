/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuText.h
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - A text file viewer, with any VDP
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUTEXT_H
#define NABUTEXT_H

#include "Z80CPU.h"
#include "drivers/NABU/NabuPC.h"

// .txt, .asc, .nfo, .diz, .me, .md, .log, .1st, .doc
bool NabuText_IsText(const char *name);

void NabuText_Start(t_Z80CPU *cpu, const uint8_t *text, uint32_t size, const char *path);
void NabuText_Stop(t_Z80CPU *cpu);

void NabuText_Line(t_Z80CPU *cpu);

#ifndef NABU_HOST
void NabuText_Run(t_Z80CPU *cpu);
#endif

#endif  // NABUTEXT_H
