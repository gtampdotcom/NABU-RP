/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuAwe.h
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - Another World (Out of This World), with an F18A or a PICO9918 (NabuAwe.c)
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUAWE_H
#define NABUAWE_H

#include "Z80CPU.h"
#include "drivers/NABU/NabuPC.h"

// PSRAM, in the banks after the biggest cartridge (as an SCI game's): its four 320x200 pages, then the
// 1M it loads its resources into, as the original did.
#define NAWE_BANK           (NABU_MSX_CART_BANK + NABU_CON_CART_BANKS)
#define NAWE_PAGES          0                                   // Banks from NAWE_BANK: one a page.
#define NAWE_BLOCK          4                                   // 16 banks.
#define NAWE_BLOCK_SIZE     (16 * MEMORY_PAGE_SIZE)
#define NAWE_MEM(cpu, b)    (&(cpu)->_z80PSRAM->RAM[(NAWE_BANK + (b)) * MEMORY_PAGE_SIZE])

// Is it one of its files the menu starts it by: BANK01 (any release), or MEMLIST.BIN (the PC's)?
bool NabuAwe_IsGame(const char *name);

// Become it. folder: the game's folder on the SD card (the menu leaves it at the cartridge's place).
void NabuAwe_Start(t_Z80CPU *cpu, const char *folder);
void NabuAwe_Stop(t_Z80CPU *cpu);

// The next scan line.
void NabuAwe_Line(t_Z80CPU *cpu);

#ifdef NABU_HOST
// PC build (mame/picoz80awe.c): a picture was made.
void NabuHost_AweFrame(void);
// PC build (mame/picoz80fw.c): what Core 0 has to do, done now.
void NabuHost_Core0(void);
#else
// A line, at the speed it should have.
void NabuAwe_Run(t_Z80CPU *cpu);
#endif

#endif  // NABUAWE_H
