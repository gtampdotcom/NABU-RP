/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            PCW8256.c
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Amstrad PCW-8256 / PCW-8512 Persona
//
//                  Everything the 8256 shares with the 9512 - gate array, bootstrap, banking,
//                  uPD765, disk imaging - is the core in PCW9512.c.  This file is the difference:
//                  the DOT MATRIX printer, and the Init that selects it.  See PCW8256.h.
//
// Credits:         Dot matrix model derived from John Elliott's JOYCE emulator (JoyceMatrix.cxx).
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Aug 2026 v1.0 - Initial write, split from the PCW-9512 driver.
//
// Notes:           See Makefile to enable/disable conditional components
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////
// This source file is free software: you can redistribute it and/or modify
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

#include <string.h>
#include "pico/stdlib.h"
#include "debug.h"
#include "drivers/Amstrad/PCW8256.h"

// ---------------------------------------------------------------------------
// I/O Handler: Dot Matrix Printer Stub (ports FC/FD)
//
// The 8256's printer controller is a different animal from the 9512's daisy
// wheel even though it answers on the same two ports:
//
//   - Writes are a 2-byte command accumulator, and unlike the daisy wheel the
//     port used makes no difference to the accumulation (JOYCE: "There seems
//     to be no difference between accessing the ports 0xFC and 0xFD - the
//     commands seem to stay the same").  There is no 9-bit hi/lo split here.
//   - Reading FCh returns a fixed healthy-controller response.
//   - Reading FDh returns the MATRIX_* status bits, which do NOT overlap the
//     daisy wheel's DAISY_* meanings at the same port.
//
// Nothing is printed - this is a stub whose job is to keep CP/M and LocoScript
// from waiting on a controller that is not there.  It does, however, have to
// track the head position: MATRIX_LCOL is active LOW and reads 0 only when the
// head is AT the left column, so firmware that homes the head by stepping left
// until the bit clears would spin for ever against a constant answer.  The
// head model is therefore real, even though the dots go nowhere.
// ---------------------------------------------------------------------------
static uint8_t __func_in_RAM(PCW8256_IO_Printer)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    t_PCW9512 *ctrl = PCW_getCtrl();
    uint8_t    lo   = addr & 0xFF;

    (void)cpu;

    if (ctrl == NULL)
        return (read ? MATRIX_NOPRINTER : data);

    // ---- Read ------------------------------------------------------------------------------------
    if (read)
    {
        if (lo == PCW_IO_PRINTER_DATA)                  // FCh: healthy controller.
            return (MATRIX_FC_RESPONSE);

        // FDh: ready, paper loaded, sheet feeder fitted, bail bar in.  MATRIX_BUSY and
        // MATRIX_FAILED stay clear - a stub is never busy and never broken.
        {
            uint8_t val = MATRIX_READY | MATRIX_PAPER | MATRIX_FEEDER | MATRIX_BAIL;

            if (ctrl->mtxHeadX > 0)                     // Active low: set only when NOT homed.
                val |= MATRIX_LCOL;
            return (val);
        }
    }

    // ---- Write: accumulate a 2-byte command ------------------------------------------------------
    if (ctrl->ptrCmdIdx < 2)
        ctrl->ptrCmd[ctrl->ptrCmdIdx++] = data;

    if (ctrl->ptrCmdIdx < 2)
        return (data);
    ctrl->ptrCmdIdx = 0;

    {
        uint8_t cmd0 = ctrl->ptrCmd[0];
        uint8_t cmd1 = ctrl->ptrCmd[1];
        int32_t move;

        switch (ctrl->mtxMode)
        {
        case MATRIX_MODE_LINEFEED:
            // Only two commands are legal mid line-feed: continue, or finish.
            if (cmd0 == 0xC0)
                ctrl->mtxMode = MATRIX_MODE_IDLE;
            break;

        case MATRIX_MODE_PRINTING:
            if (cmd0 >= 0x80 && cmd0 < 0xC0)
            {
                // Head move.  Distance is in 720ths of an inch; we keep half-pixels, so the
                // absolute scale does not matter - only whether we are still at the left column.
                move = ((int32_t)(cmd0 - 0x80) * 256) + (cmd1 ? cmd1 : 256);
                ctrl->mtxHeadX += ctrl->mtxDir * move;
            }
            else if ((cmd0 & 0xC0) == 0)
            {
                // Drawing command - the dots are discarded, the head still advances.
                ctrl->mtxHeadX += ctrl->mtxDir * (((cmd0 & 0x0E) / 2) + 5);
            }
            else if (cmd0 == 0xC0 && cmd1 == 0)
            {
                ctrl->mtxMode = MATRIX_MODE_IDLE;       // End of line.
            }
            break;

        default:                                        // MATRIX_MODE_IDLE
            switch (cmd0)
            {
            case 0xA8:
            case 0xA9:
            case 0xAA:
            case 0xAB:
                // Start printing a line: bit 0 selects direction, bit 1 the step rate.  The
                // initial move exists to get the head up to speed on real hardware.
                ctrl->mtxMode = MATRIX_MODE_PRINTING;
                ctrl->mtxDir  = (cmd0 & 0x01) ? 1 : -1;
                ctrl->mtxHeadX += ctrl->mtxDir * (cmd1 ? cmd1 : 256);
                break;

            case 0xAC:
                ctrl->mtxMode = MATRIX_MODE_LINEFEED;
                break;

            case 0xB8:
                // Reset, but only from FCh - the same byte on FDh is something else.
                if (lo == PCW_IO_PRINTER_DATA && cmd1 == 0)
                {
                    ctrl->mtxHeadX = 0;                 // Homed: MATRIX_LCOL now reads 0.
                    ctrl->mtxDir   = 1;
                    ctrl->mtxMode  = MATRIX_MODE_IDLE;
                }
                break;

            default:
                // 0x00 (initialise, FCh only) and 0xA4 (paper feed) need no state here.
                break;
            }
            break;
        }

        // The head cannot travel left of the left column.
        if (ctrl->mtxHeadX < 0)
            ctrl->mtxHeadX = 0;
    }

    return (data);
}

// ---------------------------------------------------------------------------
// PCW-8256 / PCW-8512 entry point.
//
// Hands the shared core this machine's name and printer; everything else - the
// bootstrap, gate array, banking, FDC and disk imaging - is common code.
// ---------------------------------------------------------------------------
uint8_t PCW8256_Init(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, t_drvConfig *config, const char *ifName)
{
    return (PCW_InitCommon(cpu, appConfig, config, ifName, PCW_VARIANT_8256,
                           (t_MemoryFunc)PCW8256_IO_Printer, "PCW-8256"));
}
