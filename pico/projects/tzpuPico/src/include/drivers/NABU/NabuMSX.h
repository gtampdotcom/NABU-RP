/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuMSX.h
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - MSX cartridges on the NABU's hardware
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUMSX_H
#define NABUMSX_H

#include "Z80CPU.h"
#include "drivers/NABU/NabuPC.h"

#define NMSX_CART_MAX           (NABU_MSX_CART_BANKS * MEMORY_PAGE_SIZE)
#define NMSX2_CART_MAX          (NABU_MSX2_CART_BANKS * MEMORY_PAGE_SIZE)
#define NMSX2_FILE_MAX          0x800000        // An ASCII16-X's flash: over NMSX2_CART_MAX it is kept packed (NabuMSX_LoadBig).
#define NMSX_BIOS_SIZE          0x8000
#define NMSX2_SUB_SIZE          0x4000

// Where to load the cartridge (NMSX_CART_MAX bytes) and a BIOS other than the built in one.
#define NMSX_CART(cpu)          (&(cpu)->_z80PSRAM->RAM[NABU_MSX_CART_BANK * MEMORY_PAGE_SIZE])
#define NMSX_BIOS(cpu)          (&(cpu)->_z80PSRAM->RAM[NABU_MSX_BIOS_BANK * MEMORY_PAGE_SIZE])

// Is this an MSX cartridge image?
bool NabuMSX_IsCart(const uint8_t *rom, uint32_t size, bool two);

#define NMSX2_SUB(cpu)          (&(cpu)->_z80PSRAM->RAM[NABU_MSX2_SUB_BANK * MEMORY_PAGE_SIZE])

// Become an MSX1, or if two an MSX2 (NabuMsx2.c must be loaded), with the cartridge of size bytes at NMSX_CART. ownBios: 32K are loaded at NMSX_BIOS,
// and an MSX2's sub ROM at NMSX2_SUB, else C-BIOS is used. The Z80 then has to start at 0000h; page 3 is RAM, its code there stays.
void NabuMSX_Start(t_Z80CPU *cpu, uint32_t size, bool ownBios, bool two);

// The next MSX2 has no cartridge but the disk that NabuMsx2Disk_Check has found; with nextor, its cartridge is
// Nextor's ROM (NMSX2_NEXTOR_SIZE), paged as a Sunrise IDE's.
void NabuMSX_SetDisk(bool disk, bool nextor);

// The next MSX's cartridge is nabuMsxBas, and a BASIC program of len bytes is at NMSX_BAS: as saved (FFh first),
// or as text. Its own BIOS must be there.
#define NMSX_BAS(cpu)           (NMSX_CART(cpu) + 0x8000)
#define NMSX_BAS_MAX            0x10000
void NabuMSX_SetBasic(uint32_t len);

// An MSX2 cartridge of over NMSX2_CART_MAX bytes, up to NMSX2_FILE_MAX: an ASCII16-X's, read from the SD card and packed
// in 16K pages at NMSX_CART, for NabuMSX_Start with its size. NULL, or why it cannot be.
const char *NabuMSX_LoadBig(t_Z80CPU *cpu, const char *path, uint32_t size);

// The next MSX has a MoonSound, whose FM (an OPL3's) is heard on the AY: three of its notes at a time.
void NabuMSX_SetMoon(bool on);
void NabuMSX_SetSpeed(uint8_t cpu, uint8_t vdp);        // The MSX2's: 1-4 times, 0 as fast as it can (menu.cfg).
uint8_t NabuMSX_Speed(bool vdp);
void NabuMSX_SetCard(bool on);                          // An MSX2's picture by a PICO9918 that is a V9938, or not.
bool NabuMSX_Card(void);
void NabuMSX_MenuPoll(t_Z80CPU *cpu);                   // For the MSX2's menu (NabuMsx2.c): the keyboard read,
void NabuMSX_KeysUp(void);                              // all keys up after it, a key of the matrix tapped,
void NabuMSX_Tap(uint8_t key);
void NabuMSX_Quiet(t_Z80CPU *cpu, bool on, bool ints);  // the AY quiet meanwhile (ints: the NABU's interrupts off).
bool NabuMSX_Moon(bool next);                           // FM sound: the next start's, or now.

// Where a place in an MSX2's RAM is now. Any other must not be asked for.
uint8_t NabuMSX_Slots(void);                            // Port A8.
uint8_t *NabuMSX_Ram(t_Z80CPU *cpu, uint16_t addr);

// Are the disk's registers there?
extern bool msxDiskIn;
#define NMSX_IS_DISK(addr)      (msxDiskIn && (addr) >= 0x7C00 && (addr) < 0x7F00)

// Become a NABU again, on reset. Nothing happens if it is one.
void NabuMSX_Stop(t_Z80CPU *cpu);

// Is it an MSX now?
bool NabuMSX_On(void);
bool NabuMSX_Two(void);

// Look at the keyboard if it is time to.
void NabuMSX_Idle(t_Z80CPU *cpu);

// A line of an MSX2's (228 clocks): the SCC's samples.
void NabuMSX_SccLine(t_Z80CPU *cpu);

#endif  // NABUMSX_H
