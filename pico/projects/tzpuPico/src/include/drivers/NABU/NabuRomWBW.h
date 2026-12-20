/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuRomWBW.h
// Created:         Nov 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     Z80 CPU DRIVER - NABU PC RomWBW card, physical only (the virtual card's header is
//                  NabuRomWBW.h.pre-novwbw).
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUROMWBW_H
#define NABUROMWBW_H

#include "Z80CPU.h"

uint8_t NabuRomWBW_Init(t_Z80CPU *cpu, t_drvIFConfig *config);
uint8_t NabuRomWBW_Reset(t_Z80CPU *cpu);
uint8_t NabuRomWBW_PollCB(t_Z80CPU *cpu);
uint8_t NabuRomWBW_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);

#endif
