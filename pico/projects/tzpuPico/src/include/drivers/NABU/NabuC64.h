/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuC64.h
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - Commodore 64
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUC64_H
#define NABUC64_H

#include "Z80CPU.h"

// The ROMs, at NMSX_BIOS: BASIC, the KERNAL, the characters, then a byte of flags (bit 0: PAL).
#define NC64_BASIC_AT           0x0000
#define NC64_KERNAL_AT          0x2000
#define NC64_CHARS_AT           0x4000
#define NC64_FLAGS_AT           0x5000

// Is it a .d64, a .t64 or a .prg?
bool NabuC64_IsFile(const uint8_t *file, uint32_t size);

// The ROMs from the card, to roms: the game's folder or one above it, startDir, or a MAME set (c64.zip). The name of
// the game (path, or game: what it is in its zip) says if it is NTSC. NULL: done; else why not.
const char *NabuC64_Roms(t_Z80CPU *cpu, uint8_t *roms, const char *path, const char *game, const char *startDir);

// Become a C64 with the disk, tape or program of size bytes at file (which stays there).
void NabuC64_Start(t_Z80CPU *cpu, const uint8_t *roms, const uint8_t *file, uint32_t size);
void NabuC64_Stop(t_Z80CPU *cpu);

// The next scan line.
void NabuC64_Line(t_Z80CPU *cpu);

#ifdef NABU_HOST
// PC build (mame/picoz80c64.c): a picture was made.
void NabuHost_C64Frame(void);
#else
// A line, at the speed it should have.
void NabuC64_Run(t_Z80CPU *cpu);
#endif

#endif  // NABUC64_H
