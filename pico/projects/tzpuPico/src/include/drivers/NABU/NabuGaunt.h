/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuGaunt.h
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - Gauntlet, the arcade game
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUGAUNT_H
#define NABUGAUNT_H

#include "Z80CPU.h"

// Where NabuGaunt_Load makes the image, after the zip (which must be no bigger than 1M) at NMSX_CART.
#define NGAUNT_ZIP_MAX          0x100000
#define NGAUNT_IMG(cpu)         (NMSX_CART(cpu) + NGAUNT_ZIP_MAX)

// The files of MAME's set gauntlet (rev 14), from a zip, made into the image at out. NULL: done; "": none of them is
// in it; else the name of one that is missing. Uses no RAM but out: the plugin is not loaded yet.
const char *NabuGaunt_Load(const uint8_t *zip, uint32_t size, uint8_t *out);

// Become it, with what NabuGaunt_Load made.
void NabuGaunt_Start(t_Z80CPU *cpu, const uint8_t *img);
void NabuGaunt_Stop(t_Z80CPU *cpu);

// The next scan line.
void NabuGaunt_Line(t_Z80CPU *cpu);

#ifdef NABU_HOST
// PC build (mame/picoz80gaunt.c): a picture was made.
void NabuHost_GauntFrame(void);
#else
// A line, at the speed it should have.
void NabuGaunt_Run(t_Z80CPU *cpu);
#endif

#endif  // NABUGAUNT_H
