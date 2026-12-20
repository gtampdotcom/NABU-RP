/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MSM5832.c
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - OKI MSM5832 real time clock emulation.
//                  See MSM5832.h for a description and the source reference.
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

#include <string.h>
#include <time.h>
#include "pico/stdlib.h"
#include "drivers/MSM5832.h"

void MSM5832_init(t_MSM5832 *rtc, bool mode24)
{
    memset(rtc, 0, sizeof(t_MSM5832));
    rtc->mode24 = mode24;
    MSM5832_reset(rtc);
}

void MSM5832_reset(t_MSM5832 *rtc)
{
    rtc->address = 0;
    rtc->hold    = false;
    MSM5832_update(rtc);
}

void MSM5832_setTimeValid(t_MSM5832 *rtc, bool valid)
{
    rtc->timeValid = valid;
}

// Refresh the digit registers from the wall clock plus whatever offset the guest has programmed.
void __not_in_flash_func(MSM5832_update)(t_MSM5832 *rtc)
{
    time_t     now;
    struct tm  t;
    int        hour;

    if (rtc->hold)
        return;                                // HOLD freezes the readable registers.

    now = (time_t)((uint64_t)time(NULL) + rtc->epochOffsetSec);
    if (gmtime_r(&now, &t) == NULL)
        return;

    hour = t.tm_hour;

    rtc->reg[MSM_REG_S1]   = (uint8_t)(t.tm_sec % 10);
    rtc->reg[MSM_REG_S10]  = (uint8_t)(t.tm_sec / 10);
    rtc->reg[MSM_REG_MI1]  = (uint8_t)(t.tm_min % 10);
    rtc->reg[MSM_REG_MI10] = (uint8_t)(t.tm_min / 10);

    if (rtc->mode24)
    {
        rtc->reg[MSM_REG_H1]  = (uint8_t)(hour % 10);
        rtc->reg[MSM_REG_H10] = (uint8_t)((hour / 10) | 0x08);      // Bit 3 selects 24 hour mode.
    }
    else
    {
        int pm = (hour >= 12);
        int h12 = hour % 12;
        if (h12 == 0) h12 = 12;
        rtc->reg[MSM_REG_H1]  = (uint8_t)(h12 % 10);
        rtc->reg[MSM_REG_H10] = (uint8_t)((h12 / 10) | (pm ? 0x04 : 0x00));
    }

    rtc->reg[MSM_REG_W]    = (uint8_t)t.tm_wday;                    // 0 = Sunday.
    rtc->reg[MSM_REG_D1]   = (uint8_t)(t.tm_mday % 10);
    rtc->reg[MSM_REG_D10]  = (uint8_t)(t.tm_mday / 10);
    rtc->reg[MSM_REG_MO1]  = (uint8_t)((t.tm_mon + 1) % 10);
    rtc->reg[MSM_REG_MO10] = (uint8_t)((t.tm_mon + 1) / 10);
    rtc->reg[MSM_REG_Y1]   = (uint8_t)((t.tm_year % 100) % 10);
    rtc->reg[MSM_REG_Y10]  = (uint8_t)((t.tm_year % 100) / 10);

    // The leap year indicator shares the tens-of-days register on the real part.
    {
        int year = t.tm_year + 1900;
        bool leap = ((year % 4) == 0 && (year % 100) != 0) || ((year % 400) == 0);
        if (leap)
            rtc->reg[MSM_REG_D10] |= 0x04;
    }
}

uint8_t __not_in_flash_func(MSM5832_read)(t_MSM5832 *rtc, uint8_t address)
{
    uint8_t a = (uint8_t)(address & 0x0F);

    MSM5832_update(rtc);
    rtc->address = a;

    if (a >= MSM_REG_COUNT)
        return (0x0F);                         // Unused addresses read as all ones.

    return ((uint8_t)(rtc->reg[a] & 0x0F));
}

// Writing sets the clock.  Rather than run our own oscillator, the written digits are turned back into
// a time and the difference from the system clock is kept as an offset - so the guest's clock keeps
// running accurately and a later network sync still shows through.
void MSM5832_write(t_MSM5832 *rtc, uint8_t address, uint8_t data)
{
    uint8_t a = (uint8_t)(address & 0x0F);

    if (a >= MSM_REG_COUNT)
        return;

    rtc->reg[a] = (uint8_t)(data & 0x0F);
    rtc->address = a;

    // Recompute the offset once the seconds digit is written, which is the last thing a setting
    // routine normally does.
    if (a == MSM_REG_S1)
    {
        struct tm t;
        time_t    wanted, now;
        int       hour;

        memset(&t, 0, sizeof(t));

        hour = rtc->reg[MSM_REG_H1] + (rtc->reg[MSM_REG_H10] & 0x03) * 10;
        if (!rtc->mode24 && (rtc->reg[MSM_REG_H10] & 0x04))
            hour = (hour % 12) + 12;

        t.tm_sec  = rtc->reg[MSM_REG_S1]  + rtc->reg[MSM_REG_S10]  * 10;
        t.tm_min  = rtc->reg[MSM_REG_MI1] + rtc->reg[MSM_REG_MI10] * 10;
        t.tm_hour = hour;
        t.tm_mday = rtc->reg[MSM_REG_D1]  + (rtc->reg[MSM_REG_D10] & 0x03) * 10;
        t.tm_mon  = rtc->reg[MSM_REG_MO1] + rtc->reg[MSM_REG_MO10] * 10 - 1;
        t.tm_year = rtc->reg[MSM_REG_Y1]  + rtc->reg[MSM_REG_Y10]  * 10 + 100;  // 20xx.

        wanted = mktime(&t);
        now    = time(NULL);
        if (wanted != (time_t)-1)
            rtc->epochOffsetSec = (uint64_t)(wanted - now);
    }
}

void MSM5832_setHold(t_MSM5832 *rtc, bool hold)
{
    if (!hold && rtc->hold)
    {
        rtc->hold = false;
        MSM5832_update(rtc);                   // Catch up the moment HOLD is released.
        return;
    }
    rtc->hold = hold;
}
