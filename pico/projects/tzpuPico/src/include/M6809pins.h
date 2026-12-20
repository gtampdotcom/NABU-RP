/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            M6809pins.h
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     PICO6809 v2.3 board pin map (RP2350 side).
//                  One place for the GPIO assignment of the 6809/6309 socket interface, taken from the
//                  PCB pad nets as updated 30 Oct 2026 (docs/PICO6809_DESIGN.md section 1.1). The
//                  future M6809.pio (phase 5) and the bus glue in M6809CPU.c both use these names;
//                  nothing here depends on the PIO programs existing.
//
//                  6809E mode (the Dragon) = the host supplies E and Q; 6809 mode = the board drives
//                  E and Q through U16 half b and GPIO27 reads EXTAL back through R85.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write for the pico6809 port.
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

#ifndef M6809PINS_H
#define M6809PINS_H

// Socket pins (MC6809E / HD63C09E, 40-pin DIP):
//   1 Vss    2 /NMI   3 /IRQ   4 /FIRQ  5 BS     6 BA     7 Vcc    8-23 A0-A15
//   24-31 D7-D0       32 R/W   33 BUSY (6809: DMA/BREQ)   34 E     35 Q
//   36 AVMA (6809: MRDY)       37 /RESET  38 LIC (6809: EXTAL)  39 TSC (6809: XTAL)  40 /HALT
// On the MC6809 E and Q are outputs and pins 38/39 take the crystal; see design doc 1.2 for R85.

// Address and data buses (U9/U10 244 and U8 245, all gated by ~EN from the BUSFLOAT NOR).
#define M6809_PIN_A0          0      // A0-A15 = GPIO 0-15, out.
#define M6809_PIN_A15         15
#define M6809_PIN_D0          16     // D0-D7 = GPIO 16-23, bidirectional. U8 DIR = /(R/W).
#define M6809_PIN_D7          23

// Status outputs, GPIO 24-29: one 6-bit 'out pins' group in 6809E mode (R/W, BA, BS, LIC, AVMA,
// BUSY). In 6809 mode GPIO27-29 are INPUTS (EXTAL return, MRDY, DMA/BREQ), so the group is 24-26.
#define M6809_PIN_RW          24     // R/W out (U11, ~EN gated).
#define M6809_PIN_BA          25     // BA out (U11, always enabled).
#define M6809_PIN_BS          26     // BS out (U11, always enabled).
#define M6809_PIN_LIC         27     // 6809E: LIC out (pin 38).  6809: EXTAL readback IN via R85.
#define M6809_PIN_EXTAL       27
#define M6809_PIN_AVMA        28     // 6809E: AVMA out (pin 36). 6809: MRDY in.
#define M6809_PIN_MRDY        28
#define M6809_PIN_BUSY        29     // 6809E: BUSY out (pin 33). 6809: DMA/BREQ in.
#define M6809_PIN_DMABREQ     29

// Clocks. Both are INPUTS in 6809E mode (the Dragon's SAM generates them) and are driven through U16
// half b in 6809 mode. 10K pull-downs: with no host clock both read low, which is what the boot
// self-detect (M6809CPU_detectClock) uses to tell a 6809E host from no host / a 6809-mode host.
#define M6809_PIN_Q           30     // Q leads E by 90 degrees. 22R return.
#define M6809_PIN_E           31     // E. 1K return. Watched by the self-detect.

// Control inputs (active low), outside PIO0's GPIO0-31 window.
#define M6809_PIN_nFIRQ       32
#define M6809_PIN_nIRQ        33
#define M6809_PIN_nHALT       34     // 1K series resistor (design doc 1.2 point 3).
#define M6809_PIN_BUSFLOAT    35     // TSC_OVR = BUSFLOAT, U13A NOR. ACTIVE HIGH = bus floated. R66 10K
                                     // pull-up: the board powers up floated; firmware drives it low
                                     // (bus on) only once the core is ready.
#define M6809_PIN_nNMI        36
#define M6809_PIN_nRESET      38     // Host /RESET (in); driven low only by a forced host reset.

#define M6809_PIN_COUNT       39

#endif  // M6809PINS_H
