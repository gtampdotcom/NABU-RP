/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuRomWBW.c
// Created:         Nov 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     Z80 CPU DRIVER - NABU PC RomWBW card, physical only
//
//                  Les Bird's RomWBW card, fitted between the NABU and the picoZ80: the driver in
//                  PHYSICAL mode, so every memory cycle reaches the card's own MMU. Nothing of it is
//                  emulated here.
//
//                  The virtual card (its 512K ROM from flash and 512K RAM in PSRAM banks 4-19, the
//                  16C550 on USB, the PPIDE disks on the SD card) was taken out of the build so that
//                  PSRAM is free: the menu is in bank 4 and programs (.nap) have banks 5 on. Its code
//                  is in NabuRomWBW.c.pre-novwbw and NabuRomWBW.h.pre-novwbw.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#include "Z80CPU.h"
#include <pico/printf.h>
#include "drivers/NABU/NabuPC.h"
#include "drivers/NABU/NabuRomWBW.h"

uint8_t NabuRomWBW_Reset(t_Z80CPU *cpu)
{
    (void)cpu;
    return 0;
}

uint8_t NabuRomWBW_PollCB(t_Z80CPU *cpu)
{
    (void)cpu;
    return 0;
}

uint8_t NabuRomWBW_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
{
    (void)cpu;
    (void)task;
    (void)param;
    return 0;
}

uint8_t NabuRomWBW_Init(t_Z80CPU *cpu, t_drvIFConfig *config)
{
    (void)cpu;
    if (config->isPhysical)
    {
        debugf("NabuRomWBW: Physical mode, card on the Z80 bus\r\n");
        return 1;
    }
    debugf("NabuRomWBW: the virtual card is not in this build (a physical card: PHYSICAL), off\r\n");
    return 0;
}
