/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuVideo.h
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - A video player, with an F18A or a PICO9918: MPEG-1 (.mpg) decoded here, or a .nvid
//                  made by mame/nvid.py, whose pictures are the F18A's already
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUVIDEO_H
#define NABUVIDEO_H

#include "Z80CPU.h"
#include "drivers/NABU/NabuPC.h"

// PSRAM: all from the MSX cartridge's banks to the end, for the decoder and what it reads.
#define NVID_BANK           NABU_MSX_CART_BANK
#define NVID_BANKS          (MEMORY_PAGE_BANKS - NVID_BANK)
#define NVID_MEM(cpu)       (&(cpu)->_z80PSRAM->RAM[NVID_BANK * MEMORY_PAGE_SIZE])

// Is it a video (.mpg, .mpeg, .nvid), which the menu starts it by?
bool NabuVideo_IsVideo(const char *name);

// Become it. path: the file on the SD card (the menu leaves it at the cartridge's place).
void NabuVideo_Start(t_Z80CPU *cpu, const char *path);
void NabuVideo_Stop(t_Z80CPU *cpu);

// The next scan line.
void NabuVideo_Line(t_Z80CPU *cpu);

#ifdef NABU_HOST
// PC build (mame/picoz80video.c): a picture was made.
void NabuHost_VideoFrame(void);
#else
// A line, at the speed it should have.
void NabuVideo_Run(t_Z80CPU *cpu);
#endif

#endif  // NABUVIDEO_H
