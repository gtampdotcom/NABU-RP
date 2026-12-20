/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            BBCVirt.h
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     BBC-B driver VIRTUAL mode: the CPU's RAM in the pico (no bus cycles), the host's
//                  video RAM kept current by write-through, physical ROMs captured into virtual
//                  sockets at boot, and user-selectable pacing. See docs/BBC_VIRTUAL_MODE_DESIGN.md.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write.
//
// Notes:           See Makefile to enable/disable conditional components
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////
// This source file is free software: you can redistribute it and#or modify
// it under the terms of the GNU General Public License as published
// by the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This source file is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <http://www.gnu.org/licenses/>.
/////////////////////////////////////////////////////////////////////////////////////////////////////////
#ifndef BBCVIRT_H
#define BBCVIRT_H

#include <stdint.h>
#include <stdbool.h>
#include "M6502CPU.h"

// Config parse (M6502CPU.c, the BBC-B driver object) - applied before BBCModelB_Init.
//   enable     : "type": "VIRTUAL"
//   paceMul    : "speed": real = 1 (100%), max = 0 - the only two settings
//   romCapture : "romcapture" (default true)
void    BBCVirt_SetConfig(uint8_t enable, uint8_t paceMul, uint8_t romCapture);
void    BBCVirt_SetNoCapture(uint8_t bank);
void    BBCVirt_SetPhysTiming(uint8_t lock);        // PHYSICAL "timing": locked (1, default) / free (0).         // a socket entry with "capture": false.
uint8_t BBCVirt_Enabled(void);

// Persona init (end of BBCModelB_Init): arms the RAM window, the video tracker, pacing and capture.
void    BBCVirt_Init(t_M6502CPU *cpu);

// dbgsh 'bbc virt'.
void    BBCVirt_DbgReport(void (*out)(const char *fmt, ...));
int     BBCVirt_DbgVerify(t_M6502CPU *cpu, void (*out)(const char *fmt, ...));
void    BBCVirt_DbgSpeed(uint8_t paceMul);
void    BBCVirt_DbgIoTiming(uint8_t on);
void    BBCVirt_DbgPhysTiming(uint8_t lock);        // 'bbc virt timing locked|free'.                // 1MHz stretch + real-time I/O placement.

#endif // BBCVIRT_H
