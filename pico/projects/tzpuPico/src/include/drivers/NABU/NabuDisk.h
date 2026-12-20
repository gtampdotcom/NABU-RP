/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuDisk.h
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - The floppy and hard disk option cards, their disks images on the SD card
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUDISK_H
#define NABUDISK_H

#include "Z80CPU.h"

// The floppy card in the first option slot (MAME's -option1 fdc) and the hard disk card in the second
// (-option2 hdd), unless a physical card is there: then the next free ones.
#define NDISK_FDC_ID            0x10    // What their last port reads.
#define NDISK_HDD_ID            0xE8

enum { NDISK_A = 0, NDISK_B, NDISK_HARD, NDISK_DRIVES };

// A floppy (.img: 200K, 400K or 800K) or a hard disk (.chd, uncompressed).
bool NabuDisk_IsImage(const char *path);
bool NabuDisk_IsHard(const char *path);

// The images, as menu.cfg has them: floppy=, floppyb=, hard=. "" = none.
const char *NabuDisk_Path(t_Z80CPU *cpu, int drive);
void NabuDisk_SetPath(t_Z80CPU *cpu, int drive, const char *path);

// Core 0: read the images in (the floppies whole, the hard disk's map), and find them free slots.
// NULL, or what is wrong with one ("No free option slot").
// What was written to the old ones must be flushed (NabuDisk_Flush) before their paths change.
const char *NabuDisk_Mount(t_Z80CPU *cpu);

// Core 0: what was written to the floppies, to the card.
void NabuDisk_Flush(t_Z80CPU *cpu);

// The cards on (their ports), or off after a reset. Core 1.
void NabuDisk_Start(t_Z80CPU *cpu);
void NabuDisk_Stop(t_Z80CPU *cpu);
bool NabuDisk_On(t_Z80CPU *cpu);

// Power on: nothing mounted.
void NabuDisk_Init(t_Z80CPU *cpu);

// Core 1: what port xF of each option slot reads (FFh: no card), as found after the reset.
const uint8_t *NabuDisk_Slots(t_Z80CPU *cpu);

// Core 1: the jobs' answers.
void NabuDisk_PollCB(t_Z80CPU *cpu);

// The ports of both cards.
uint8_t NabuDisk_IO(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);

#endif // NABUDISK_H
