/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            psram.h
// Created:         Jan 2025
// Version:         v1.0
// Author(s):       Philip Smart
// Description:     Functions to initialise, configure and test the PSRAM and QSPI interace.
// Credits:         Original code came from the internet but I dont have the authors details.
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:   v1.00 Jan 2025 - Initial write.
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
#include "pico/stdlib.h"

#ifndef MICROPY_INCLUDED_RP2_MACHINE_PSRAM_H
#define MICROPY_INCLUDED_RP2_MACHINE_PSRAM_H

#define PSRAM_LOCATION _u(0x11000000)

extern void psram_set_qmi_timing();
extern void psram_set_flash_timing_for_freq(uint32_t target_sys_hz);
extern void psram_timing(int freq);
extern size_t psram_init(uint cs_pin, int freq);

#endif
