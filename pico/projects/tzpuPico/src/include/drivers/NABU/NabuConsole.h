/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuConsole.h
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - ColecoVision and SG-1000 cartridges on the NABU's hardware
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUCONSOLE_H
#define NABUCONSOLE_H

#include "Z80CPU.h"
#include "drivers/NABU/NabuPC.h"
#include "drivers/NABU/NabuMSX.h"
#include "drivers/NABU/NabuPce.h"
#include "drivers/NABU/NabuGb.h"
#include "drivers/NABU/NabuSnes.h"

#define NCON_COLECO_BIOS_SIZE   0x2000

#define NCON_CART_MAX           (NABU_CON_CART_BANKS * MEMORY_PAGE_SIZE)    // Sega; NMSX_CART_MAX otherwise.
#define NCON_ZIP_MAX            ((MEMORY_PAGE_BANKS - NABU_MSX_CART_BANK) * MEMORY_PAGE_SIZE)

typedef enum { NCON_NONE = 0, NCON_COLECO, NCON_SG1000, NCON_SMS, NCON_GG, NCON_MSX2, NCON_NES, NCON_PCE, NCON_VEC, NCON_GAL, NCON_AGI, NCON_SCI, NCON_GB, NCON_SNES, NCON_AWE, NCON_DOOM, NCON_WEB, NCON_VIDEO, NCON_TI, NCON_GAUNT, NCON_C64, NCON_NATIVE, NCON_A26, NCON_TEXT, NCON_XT } t_NabuConsole;

// Master System and Game Gear.
#define NCON_IS_SEGA(type)      ((type) == NCON_SMS || (type) == NCON_GG)
// Those with a CPU of their own. The Z80 is halted.
#define NCON_IS_OWN(type)       ((type) >= NCON_NES)
#define NCON_IS_FREE(type)      (NCON_IS_SEGA(type) || (type) >= NCON_MSX2)      // Their clocks are not the NABU's.
#define NCON_IS_F18A(type)      (NCON_IS_FREE(type) && (type) != NCON_VEC && (type) != NCON_MSX2 && (type) != NCON_TI && (type) != NCON_NATIVE && (type) != NCON_A26 && (type) != NCON_TEXT && (type) != NCON_WEB)     // They need one.

// Where the file goes, and how big it can be. A PC Engine needs no BIOS there. A zip (NCON_GAL) can fill the PSRAM
// from there: a SNES game is unpacked over it (NabuMenu.c).
#define NCON_FILE(cpu, type)    ((type) == NCON_PCE ? NMSX_BIOS(cpu) : NMSX_CART(cpu))
#define NCON_FILE_MAX(type)     ((type) == NCON_PCE ? NPCE_CARD_MAX : (type) == NCON_GB ? NGB_CART_MAX : (type) == NCON_SNES ? NSNES_CART_MAX : (type) == NCON_GAL ? NCON_ZIP_MAX : (type) == NCON_MSX2 ? NMSX2_CART_MAX : NCON_IS_FREE(type) ? NCON_CART_MAX : NMSX_CART_MAX)

// Is this a cartridge image of that console?
bool NabuConsole_IsCart(t_NabuConsole type, const uint8_t *rom, uint32_t size);

// Become one with the cartridge of size bytes at NMSX_CART. The ColecoVision's BIOS must be at NMSX_BIOS.
// The Z80 then has to start at 0000h. Its code at F000h stays until it has.
void NabuConsole_Start(t_Z80CPU *cpu, t_NabuConsole type, uint32_t size);

// Become a NABU again, on reset. Nothing happens if it is one.
void NabuConsole_Stop(t_Z80CPU *cpu);

t_NabuConsole NabuConsole_On(void);

// The TV/NABU key was pressed in a native program (NCON_NATIVE): it ends. Asked once.
bool NabuConsole_ExitAsked(void);
bool NabuConsole_HelpAsked(void);     // TV/NABU in a native program that asks for it.

// Loads its plugin.
void NabuConsole_Load(t_NabuConsole type);

// Nothing but the drivers' interrupts is seen.
void NabuConsole_HideInt(bool hide);

// The AY, if it is not told already.
void NabuConsole_Psg(t_Z80CPU *cpu, uint8_t reg, uint8_t data);

// An SN76489's byte, as the AY's sound.
void NabuConsole_Sn(t_Z80CPU *cpu, uint8_t data);

// Samples: channel C at this volume (0-15), its tone and noise off, the tones kept off it. -1: they may have it again.
void NabuConsole_Talk(t_Z80CPU *cpu, int level);

// Tell it again.
void NabuConsole_PsgForget(uint8_t reg);

// A digit on the keyboard is held down.
bool NabuConsole_Digit(int digit);

// The next byte from the keyboard, as it sent it, -1 if none. Only for an AGI game.
int NabuConsole_Key(void);

// Joystick n (0, 1) as it is now: bit 0 left, 1 down, 2 right, 3 up, 4 the button. For a native program.
uint8_t NabuConsole_Joy(int n);

// A NES controller: A B select start up down left right, A is bit 0.
uint8_t NabuConsole_NesPad(int player);

// A SNES controller as its auto-read has it: B Y select start up down left right A X L R, B is bit 15.
uint16_t NabuConsole_SnesPad(int player);

// Look at the keyboard if it is time to.
void NabuConsole_Idle(t_Z80CPU *cpu);

// For the PC build: the Z80 is about to read this address.
void NabuConsole_Reading(t_Z80CPU *cpu, uint16_t address);

#endif  // NABUCONSOLE_H
