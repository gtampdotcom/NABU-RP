/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuAgi.h
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - Sierra's AGI games, with an F18A or a PICO9918 and the AY
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUAGI_H
#define NABUAGI_H

#include "Z80CPU.h"
#include "drivers/NABU/NabuPC.h"

// The game's files: a t_NabuAgiDir, then the files. In the banks after the biggest cartridge.
#define NAGI_BANK           (NABU_MSX_CART_BANK + NABU_CON_CART_BANKS)
#define NAGI_FILES(cpu)     (&(cpu)->_z80PSRAM->RAM[NAGI_BANK * MEMORY_PAGE_SIZE])
#define NAGI_FILES_MAX      ((MEMORY_PAGE_BANKS - NAGI_BANK) * MEMORY_PAGE_SIZE)
#define NAGI_COUNT          22                                  // LOGDIR PICDIR VIEWDIR SNDDIR OBJECT WORDS.TOK VOL.0-15
#define NAGI_MAGIC          0x32494741                          // "AGI2"

#define NAGI_SAVE_LEN       200

typedef struct
{
    uint32_t magic;
    uint32_t at[NAGI_COUNT], size[NAGI_COUNT];                  // From the start of it. Size 0: not there.
    char     save[NAGI_SAVE_LEN];                               // Saved games: this and .0 to .9 (the menu's).
} t_NabuAgiDir;

// The name of file i, to buf (12 bytes).
const char *NabuAgi_Name(int i, char *buf);

// Its number, -1 if it is not one of them. Folders in front of it are skipped.
int NabuAgi_File(const char *name);

// Is it a zip with a game in it, that fits? Uses no variables.
bool NabuAgi_InZip(const uint8_t *zip, uint32_t size);

// Become it. zip: the game as a zip, or NULL if its files are at NAGI_FILES already.
void NabuAgi_Start(t_Z80CPU *cpu, const uint8_t *zip, uint32_t size);
void NabuAgi_Stop(t_Z80CPU *cpu);

// The next scan line.
void NabuAgi_Line(t_Z80CPU *cpu);

#ifdef NABU_HOST
// PC build (mame/picoz80agi.c): a picture was made.
void NabuHost_AgiFrame(void);
#else
// A line, at the speed it should have.
void NabuAgi_Run(t_Z80CPU *cpu);
#endif

#endif  // NABUAGI_H
