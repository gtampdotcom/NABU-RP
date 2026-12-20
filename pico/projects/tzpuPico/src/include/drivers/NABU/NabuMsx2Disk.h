/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuMsx2Disk.h
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - An MSX2's hard disk: a disk image on the SD card
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUMSX2DISK_H
#define NABUMSX2DISK_H

#include "Z80CPU.h"

#define NMSX2_DISK_CART         0x4000
#define NMSX2_NEXTOR_SIZE       0x20000         // Nextor's ROM for the Sunrise IDE, nextor.rom.

// Core 0: is this a disk with SymbOS, or one with a program for MSX-DOS? If so its cartridge is made at cart, and
// NULL returned, else what is wrong. *nextor: in, nextor.rom is there; out, it is to start the disk (not SymbOS),
// and no cartridge is made.
const char *NabuMsx2Disk_Check(t_Z80CPU *cpu, const char *path, uint8_t *cart, bool *nextor);

// The IDE registers, 7C00-7FFF of slot 1.
uint8_t NabuMsx2Disk_Read(t_Z80CPU *cpu, uint16_t addr);
void NabuMsx2Disk_Write(t_Z80CPU *cpu, uint16_t addr, uint8_t data);

// The port of msx2dos.asm.
uint8_t NabuMsx2Disk_Dos(t_Z80CPU *cpu, bool read, uint8_t data);

// Seconds since 1970, or since it was started if the time is not known.
uint64_t NabuMsx2Disk_Time(t_Z80CPU *cpu);

// Nobody waits for its last job any more: its answer must not stay in the queue.
void NabuMsx2Disk_Drop(t_Z80CPU *cpu);

// The disk that NabuMsx2Disk_Check found: is it SymbOS?
bool NabuMsx2Disk_SymbOS(t_Z80CPU *cpu);

// What it is at, in the log.
void NabuMsx2Disk_Log(t_Z80CPU *cpu);

#endif  // NABUMSX2DISK_H
