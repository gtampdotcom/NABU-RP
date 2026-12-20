/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuWeb.h
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - A web browser: HTML pages and their pictures, from the network adapter (RetroNET)
//                  or the SD card, with an F18A or a PICO9918
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUWEB_H
#define NABUWEB_H

#include "Z80CPU.h"
#include "drivers/NABU/NabuPC.h"

// PSRAM: all from the MSX cartridge's banks to the end, for the page, its pictures and what is drawn.
#define NWEB_BANK           NABU_MSX_CART_BANK
#define NWEB_BANKS          (MEMORY_PAGE_BANKS - NWEB_BANK)
#define NWEB_MEM(cpu)       (&(cpu)->_z80PSRAM->RAM[NWEB_BANK * MEMORY_PAGE_SIZE])

// Is it a page (.htm, .html), or a link to one (.url: its first line, a URL), which the menu starts it by?
bool NabuWeb_IsPage(const char *name);

// Become it. path: the file on the SD card (the menu leaves it at the cartridge's place).
void NabuWeb_Start(t_Z80CPU *cpu, const char *path);
void NabuWeb_Stop(t_Z80CPU *cpu);

// The next scan line.
void NabuWeb_Line(t_Z80CPU *cpu);

#ifdef NABU_HOST
// PC build (mame/picoz80web.c): a picture was made.
void NabuHost_WebFrame(void);
#else
// A line, at the speed it should have.
void NabuWeb_Run(t_Z80CPU *cpu);
#endif

#endif  // NABUWEB_H
