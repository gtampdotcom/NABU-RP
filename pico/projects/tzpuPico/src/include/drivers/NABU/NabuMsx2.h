/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuMsx2.h
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - The MSX2's V9938 on an F18A
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUMSX2_H
#define NABUMSX2_H

#include "Z80CPU.h"

// The V9938 as after power on. NabuConsole_Load must have been called.
void NabuMsx2_Start(t_Z80CPU *cpu);
void NabuMsx2_Stop(t_Z80CPU *cpu);

// Ports 98-9B: 0-3.
uint8_t NabuMsx2_VDP(t_Z80CPU *cpu, bool read, uint8_t port, uint8_t data);

// The next line. In the PC build MAME calls it.
void NabuMsx2_Line(t_Z80CPU *cpu);

// Call at every opcode fetch.
void NabuMsx2_Run(t_Z80CPU *cpu);

// A byte from the keyboard: true if it is the menu's (TV/NABU opens it; while it is there, all are its).
bool NabuMsx2_MenuKey(uint8_t b);
extern volatile bool NabuMsx2_MenuOn;                   // The menu asked for or there: NabuMsx2_Menu then, for an MSX1.
void NabuMsx2_Menu(t_Z80CPU *cpu);
void NabuMsx2_MenuGone(void);
#ifdef NABU_HOST
int NabuMsx2_MenuHold(uint16_t a);                      // An MSX1's memory meanwhile, or -1.
#endif

#ifdef NABU_HOST
void NabuHost_Msx2Frame(void);
#endif

#endif  // NABUMSX2_H
