/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuF18A.h
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - The F18A as the consoles' VDPs use it
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUF18A_H
#define NABUF18A_H

#include "Z80CPU.h"

extern uint8_t        phys[0x4000];             // What its VRAM, registers and palette have.
extern uint8_t        physReg[64];
extern bool           physRegKnown[64];
extern uint16_t       physPal[64];
extern bool           f18Restore;               // Set when it was taken over.
extern bool     f18V9938;
void NabuF18A_NoV9938(t_Z80CPU *cpu);
extern const uint16_t tmsColours[16];

void f18Ctl(t_Z80CPU *cpu, uint8_t data);
void f18RegNow(t_Z80CPU *cpu, uint8_t r, uint8_t data);
void f18Reg(t_Z80CPU *cpu, uint8_t r, uint8_t data);
// Writes what differs.
void f18Put(t_Z80CPU *cpu, uint32_t addr, const uint8_t *data, uint32_t len);
void f18Colour(t_Z80CPU *cpu, uint8_t first, const uint16_t *rgb, int count);
void f18Palette(t_Z80CPU *cpu, const uint16_t *rgb, int count);
void f18Unlock(t_Z80CPU *cpu);

// Is the VDP an F18A or a PICO9918? It is locked again, registers 1 and 7 are as they were.
bool NabuF18A_Present(t_Z80CPU *cpu);
uint8_t NabuF18A_ScanLine(t_Z80CPU *cpu);
extern uint32_t f18Writes;

// While f18QOn, registers, VRAM and palette are not written but put in a queue (phys etc. have them already);
// f18QFlush() writes it, and ends that.
#define F18_QUEUE      0x8000
extern uint8_t       *f18Q;                     // F18_QUEUE bytes.
extern uint32_t       f18QLen;
extern bool           f18QOn;
#ifdef NABU_HOST
void f18QSome(t_Z80CPU *cpu, int writes);             // So many of it, for a test: the board's speed.
#endif
void f18QFlush(t_Z80CPU *cpu);

// Which: NF18_*. ver: the F18A version (SR14), a PICO9918's firmware version and its patch. As Present.
enum { NF18_NONE = 0, NF18_F18A, NF18_PICO, NF18_PICO_PRO };
uint8_t NabuF18A_Identify(t_Z80CPU *cpu, uint8_t ver[3]);

// The palette and registers as the NABU expects them. Nothing happens if they are, or if it is still used.
void NabuF18A_Restore(t_Z80CPU *cpu);

#endif  // NABUF18A_H
