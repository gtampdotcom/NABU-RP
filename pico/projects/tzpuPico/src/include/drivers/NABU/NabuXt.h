/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuXt.h
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - an IBM PC/XT of its own, DOS from a disk image (NabuXt.c)
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUXT_H
#define NABUXT_H

#include "Z80CPU.h"
#include "drivers/NABU/NabuPC.h"

// PSRAM from the MSX cartridge's banks: 640K of RAM, the BIOS's 64K, the disk image.
#define NXT_MEM(cpu)        (&(cpu)->_z80PSRAM->RAM[NABU_MSX_CART_BANK * MEMORY_PAGE_SIZE])
#define NXT_DISK_MAX        (2880u * 1024u)
#define NXT_HDD_NAME        "HDD.IMG"                   // Beside a floppy disk image: drive C:.

// A PC disk image: .ima, .vfd, or .img in a folder named pc or dos.
bool NabuXt_IsDisk(const char *name);

// Become it. path: the disk image on the SD card (the menu leaves it at the cartridge's place).
void NabuXt_Start(t_Z80CPU *cpu, const char *path);
void NabuXt_Stop(t_Z80CPU *cpu);

// The next scan line.
void NabuXt_Line(t_Z80CPU *cpu);

#ifdef NABU_HOST
// PC build (mame/picoz80xt.c): a picture was made.
void NabuHost_XtFrame(void);
// PC build (mame/picoz80fw.c): what Core 0 has to do, done now.
void NabuHost_Core0(void);
#else
// A line, at the speed it should have.
void NabuXt_Run(t_Z80CPU *cpu);
#endif

#endif  // NABUXT_H
