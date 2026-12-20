/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuSega.h
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - The Master System's and Game Gear's VDP on an F18A
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUSEGA_H
#define NABUSEGA_H

#include "Z80CPU.h"

#define NSEGA_LINE_CYCLES       228

// Take over the F18A. Its VRAM must be all zeros.
void NabuSega_Start(t_Z80CPU *cpu, bool gameGear);

// No bus access here: the F18A is restored by NabuF18A_Restore later.
void NabuSega_Stop(t_Z80CPU *cpu);

// The VDP's ports.
uint8_t NabuSega_VDP(t_Z80CPU *cpu, bool read, bool control, uint8_t data);
uint8_t NabuSega_Counter(bool horizontal);

// The next scan line starts.
void NabuSega_Line(t_Z80CPU *cpu);

#ifdef NABU_HOST
// PC build (mame/picoz80fw.c): a picture was made.
void NabuHost_SegaFrame(void);
#else
// Called at every instruction: counts the clocks and starts the lines, at the speed they should have.
void NabuSega_Run(t_Z80CPU *cpu);
#endif

#endif  // NABUSEGA_H
