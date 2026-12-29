/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuNative.h
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - native RP2350 programs (.rp2, NabuApp.h).
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUNATIVE_H
#define NABUNATIVE_H

#include "Z80CPU.h"
#include "drivers/NABU/NabuPC.h"
#include "drivers/NABU/NabuApp.h"

// PSRAM: from the bank after the menu's to the end. The program, if it is not in SRAM, then what it is given
// (t_NappApi.mem), then the listing buffer. Banks 5-20 free, the menu's listing (read again after the reset back to
// it), its IPL, and the consoles' banks: none of them in use while a program runs.
#define NNAT_BANK           (NABU_MENU_BANK + 1)
#define NNAT_BANKS          (MEMORY_PAGE_BANKS - NNAT_BANK)
#define NNAT_MEM(cpu)       (&(cpu)->_z80PSRAM->RAM[NNAT_BANK * MEMORY_PAGE_SIZE])

// The SD card for Z80 programs, on the menu's ports once it has gone (NMENU_IO_CMD 30h, NMENU_IO_DATA 31h):
//   OUT (31h): an argument byte. OUT (30h): a command, done when the OUT is (the Z80 waits). The arguments are
//   then gone. IN (30h): how it went, 0 well, 2 not. IN (31h): its results, a byte at a time (0 after them).
// It is off until "NSD" to 31h and then HELLO to 30h: till then the ports reach the bus. Paths are in the menu's
// folder (the start directory), '/' or '' between folders, zero terminated; ".." is refused. Numbers are little
// endian.
#define NNSD_HELLO      0xA0    // "NSD" -> 'N' 'S' 'D', the version, the most data a READ gives (16 bits).
#define NNSD_SIZE       0xA1    // path -> size (32 bits), 1 if a folder.
#define NNSD_READ       0xA2    // offset (32), length (16, at most 1024), path -> the length read (16), the bytes.
#define NNSD_WRITE      0xA3    // path, the bytes (the rest of the arguments, up to 1024): a new file (or replaced).
#define NNSD_WRITEAT    0xA4    // offset (32), path, the bytes: at offset, which may be the size (to append).
#define NNSD_LIST       0xA5    // first entry (16), at most (8, up to 16), path -> the count (8), then each: 1 if a
                                // folder, its size (32), its name's length (8), the name. Unsorted.
#define NNSD_WHERE      0xA6    // -> the menu's folder from the card's root, 0, what was booted (as the paths here), 0.
#define NNSD_BYE        0xAF    // The ports reach the bus again.
#define NNSD_VERSION    1

// Its ports' handler: true if it took the access (*result for a read).
bool NabuNative_SdIO(t_Z80CPU *cpu, bool read, uint8_t port, uint8_t data, uint8_t *result);
// Off again (at a reset).
void NabuNative_SdReset(void);
bool NabuNative_UsedCards(void);               // The last program wrote to the option cards' ports (C0h-FFh).

// A .nap?
bool NabuNative_IsApp(const char *name);

// Plugins (Core 0, the menu): the .nap files in <startDir>/plugins/ with a manifest, read again. PluginFor: the
// plugin that opens the file at path, NULL = none. Plugins: how many there are.
void NabuNative_Scan(const char *startDir);
const char *NabuNative_PluginFor(const char *path);
bool NabuNative_Named(const char *base);         // A plugin opens a file of that name (names=), whatever its ending.
const char *NabuNative_PluginForKind(const char *kind, const char *path);
int NabuNative_Plugins(void);
// One more, by its first bytes: a .nap that is not on the card (NabuNet.h). After those of the card.
bool NabuNative_AddPlugin(const char *path, const void *head, int len);

// Become it. path: the .nap on the SD card, then after its zero the file it is to open ("" = none): the menu
// leaves them at the cartridge's place. It is read at the first Run (Line).
void NabuNative_Start(t_Z80CPU *cpu, const char *path);
// A game unpacked for the next plugin started (NabuMenu.c, a zip's): where it may go, size bytes at the top of the
// plugins' PSRAM (NULL if they do not fit); then that it is there (NULL, 0: none). The plugin gets it as api->fileData.
// end: below it, NULL: the top.
uint8_t *NabuNative_FileAt(t_Z80CPU *cpu, uint32_t size, uint8_t *end);
void NabuNative_SetFile(uint8_t *data, uint32_t size);
void NabuNative_Stop(t_Z80CPU *cpu);

// Two lines of text on a cleared text screen (the menu's font).
void NabuNative_Text(t_Z80CPU *cpu, const char *line1, const char *line2);

#ifdef NABU_HOST
// A scan line: the program runs until it is idle.
void NabuNative_Line(t_Z80CPU *cpu);
void NabuHost_Core0(void);
void NabuHost_Log(const char *text);
// mame/picoz80native.c: the program built in by that name, NULL = none.
t_NappMain NabuHost_NativeApp(const char *name);
#else
// It runs, until it ends: then back to the menu.
void NabuNative_Run(t_Z80CPU *cpu);
void NabuNative_Line(t_Z80CPU *cpu);
#endif

#endif  // NABUNATIVE_H
