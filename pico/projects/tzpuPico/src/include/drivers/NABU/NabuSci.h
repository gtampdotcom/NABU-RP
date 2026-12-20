/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuSci.h
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - Sierra's SCI1 (VGA) games, with an F18A or a PICO9918
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUSCI_H
#define NABUSCI_H

#include "Z80CPU.h"
#include "drivers/NABU/NabuPC.h"

// PSRAM, in the banks after the biggest cartridge (as an AGI game's): the three screens, the scratch area,
// a saved game being written, the sample playing, then the cache (with the script images, the hunks and
// the screen).
#define NSCI_BANK           (NABU_MSX_CART_BANK + NABU_CON_CART_BANKS)
#define NSCI_VIS            0                                   // Banks from NSCI_BANK.
#define NSCI_PRI            1
#define NSCI_CTL            2
#define NSCI_SCRATCH        3                                   // Two banks.
#define NSCI_FILE           5                                   // Two banks.
#define NSCI_FILE_MAX       (2 * MEMORY_PAGE_SIZE)
#define NSCI_PCM            7                                   // The sample: its AY levels.
#define NSCI_PCM_MAX        MEMORY_PAGE_SIZE
#define NSCI_POOL           8                                   // To the last bank.
#define NSCI_MEM(cpu, b)    (&(cpu)->_z80PSRAM->RAM[(NSCI_BANK + (b)) * MEMORY_PAGE_SIZE])
#define NSCI_POOL_SIZE      ((MEMORY_PAGE_BANKS - NSCI_BANK - NSCI_POOL) * MEMORY_PAGE_SIZE)

// Is it the RESOURCE.MAP of a game? Folders in front of it are skipped.
bool NabuSci_IsMap(const char *name);

// Become it. folder: the game's folder on the SD card, as a string (the menu leaves it at the cartridge's place).
void NabuSci_Start(t_Z80CPU *cpu, const char *folder);
void NabuSci_Stop(t_Z80CPU *cpu);

// The next scan line.
void NabuSci_Line(t_Z80CPU *cpu);

#ifdef NABU_HOST
// PC build (mame/picoz80sci.c): a picture was made.
void NabuHost_SciFrame(void);
// PC build (mame/picoz80fw.c): what Core 0 has to do, done now.
void NabuHost_Core0(void);
#else
// A line, at the speed it should have.
void NabuSci_Run(t_Z80CPU *cpu);
#endif

#endif  // NABUSCI_H
