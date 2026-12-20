/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuNet.h
// Description:     NABU PC - files that are not on the SD card: what the Network files program (napp/net, in the
//                  firmware itself) fetched from the network adapter's store, kept in PSRAM at paths "hcca/...".
//                  Everything that reads the card by path (ESP_readFile and the others) finds them there, so a file
//                  can be run with no card in. Gone when another file is booted.
//
// Copyright:       (c) 2026 NABU persona contributors
// License:         GNU General Public License v3.0
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////
#ifndef NABUNET_H
#define NABUNET_H

#include <stdint.h>
#include <stdbool.h>

#define NNET_DIR            "hcca"                      // What their paths start with, then '/'.
#define NNET_PROGRAM        NNET_DIR "/net.nap"         // Network files: built in, always there.
#define NNET_SYS            NNET_DIR "/sys/"            // System ROMs: found by their name in any folder, if the file
                                                        // asked for is in the store's folders.
#define NNET_POS            256                         // What the program keeps over a reset (where it was).

enum { NNET_ANY, NNET_MSX2, NNET_MSX2_DISK };           // What the memory is for: the MSX2 needs some of it.

void     NabuNet_Init(uint8_t *psram);                  // The emulated RAM (_z80PSRAM->RAM).
void     NabuNet_Clear(int use);                        // None, and room for NNET_x.
uint8_t *NabuNet_Add(const char *path, uint32_t size);  // Room for one (its bytes to be written), NULL: no room.
uint32_t NabuNet_Room(void);
uint8_t *NabuNet_Base(void);                            // Where they start, NULL: there are none.
void     NabuNet_Last(const char *path);                // Moved to be the lowest, so that its memory can be used again.
void     NabuNet_Drop(const char *path);                // Forgotten: it was the lowest.
char    *NabuNet_Pos(void);
const char *NabuNet_Name(int i);                        // The path of the i-th, NULL after the last.

// Was it fetched (or a system ROM of its name)? Then these are what reads it, not the card. Any other path is the card's,
// in hcca/ too: what a game run from here saves is there, if there is a card.
bool           NabuNet_Has(const char *path);
const uint8_t *NabuNet_Find(const char *path, uint32_t *size);  // NULL: there is no such file.
int  NabuNet_Read(const char *path, uint32_t at, void *to, uint32_t len);       // The bytes read, 0 none.
bool NabuNet_Write(const char *path, uint32_t at, const void *from, uint32_t len);      // In place, not longer.
bool NabuNet_Stat(const char *path, uint32_t *size, bool *isDir);
int  NabuNet_Dir(const char *path, uint32_t start, char *buf, int len);         // As the ESP32's listing; -1 none.

#endif
