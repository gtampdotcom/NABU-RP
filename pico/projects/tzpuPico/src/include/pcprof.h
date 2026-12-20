/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            pcprof.h
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     Core-1 PC-sampling profiler (debug shell 'pcprof'), shared by the Z80 and 6502 engines.
//                  PCPROF_POLL() goes in the engine's Core-1 loop; it costs one flag test when idle.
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

#ifndef PCPROF_H
#define PCPROF_H

#include <stdint.h>

#define PCPROF_RAM_BASE   0x20000000u      // On-chip SRAM: the code the engines run from.
#define PCPROF_RAM_SIZE   0x00082000u
#define PCPROF_SHIFT      5u               // 32-byte code blocks.
#define PCPROF_BINS       (PCPROF_RAM_SIZE >> PCPROF_SHIFT)

#if defined(INCLUDE_DBGSH) && !defined(BUILD_SIM)
extern volatile uint32_t *g_pcProfHist;                              // PCPROF_BINS counters (allocated by dbgsh).
extern volatile uint32_t  g_pcProfFlash, g_pcProfOther, g_pcProfTotal;
extern volatile uint8_t   g_pcProfReq;                               // 1 = start, 2 = stop: applied by Core 1.
extern volatile uint8_t   g_pcProfOn;

void PcProf_apply(void);                                             // Core 1: act on g_pcProfReq.
#define PCPROF_POLL()   do { if (g_pcProfReq) PcProf_apply(); } while (0)
#else
#define PCPROF_POLL()   do { } while (0)
#endif

#endif  // PCPROF_H
