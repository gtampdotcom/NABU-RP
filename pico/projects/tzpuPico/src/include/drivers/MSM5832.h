/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MSM5832.h
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - OKI MSM5832 real time clock emulation.
//                  Thirteen BCD digit registers addressed four bits at a time, the classic Z80 era RTC.
//
//                  Time comes from the system clock rather than a battery backed oscillator: the
//                  picoZ80 has no battery backed RTC of its own, but the ESP32 sets the system time
//                  from the network, so a virtual clock can report the real date and time rather than
//                  a stub. If the time has never been set the clock free runs from the configured
//                  starting point.
// Credits:         OKI MSM5832 data sheet.
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Aug 2026 v1.0 - Initial write.
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////
// This source file is free software: you can redistribute it and/or modify it under the terms of the
// GNU General Public License as published by the Free Software Foundation, either version 3 of the
// License, or (at your option) any later version.
//
// This source file is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without
// even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General
// Public License for more details.
//
// You should have received a copy of the GNU General Public License along with this program. If not,
// see <http://www.gnu.org/licenses/>.
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef MSM5832_H
#define MSM5832_H

#include <stdint.h>
#include <stdbool.h>

// Register addresses (A3-A0), each holding one BCD digit.
#define MSM_REG_S1          0x0    // Seconds, units.
#define MSM_REG_S10         0x1    // Seconds, tens.
#define MSM_REG_MI1         0x2    // Minutes, units.
#define MSM_REG_MI10        0x3    // Minutes, tens.
#define MSM_REG_H1          0x4    // Hours, units.
#define MSM_REG_H10         0x5    // Hours, tens (plus 12/24 and AM/PM bits).
#define MSM_REG_W           0x6    // Day of week, 0 = Sunday.
#define MSM_REG_D1          0x7    // Day of month, units.
#define MSM_REG_D10         0x8    // Day of month, tens (plus leap year bit).
#define MSM_REG_MO1         0x9    // Month, units.
#define MSM_REG_MO10        0xA    // Month, tens.
#define MSM_REG_Y1          0xB    // Year, units.
#define MSM_REG_Y10         0xC    // Year, tens.
#define MSM_REG_COUNT       13

typedef struct
{
    uint8_t  reg[16];              // The thirteen digit registers (upper three unused).
    uint8_t  address;              // Latched address lines.
    bool     hold;                 // HOLD input: freezes the readable registers.
    bool     mode24;               // 24 hour mode (H10 bit 3).
    uint64_t epochOffsetSec;       // Added to the system clock, so the guest can set the time.
    bool     timeValid;            // The system clock has been set from the network.
} t_MSM5832;

void    MSM5832_init(t_MSM5832 *rtc, bool mode24);
void    MSM5832_reset(t_MSM5832 *rtc);

// Refresh the digit registers from the current time.  Called before a read unless HOLD is asserted.
void    MSM5832_update(t_MSM5832 *rtc);

uint8_t MSM5832_read(t_MSM5832 *rtc, uint8_t address);
void    MSM5832_write(t_MSM5832 *rtc, uint8_t address, uint8_t data);
void    MSM5832_setHold(t_MSM5832 *rtc, bool hold);

// Tell the model the wall clock is trustworthy (the ESP32 has synchronised it).
void    MSM5832_setTimeValid(t_MSM5832 *rtc, bool valid);

#endif  // MSM5832_H
