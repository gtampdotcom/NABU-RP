/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            AcornDisc.h
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - Acorn disc image helpers shared by the BBC floppy and Winchester
//                  drivers: blank (formatted, empty) DFS and ADFS discs so a RAM disc or a new image
//                  mounts and works at once, and the "ram:" drive-spec parser.
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write.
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
#ifndef ACORNDISC_H
#define ACORNDISC_H

#define ACORNDISC_ADFS_BLANK_BYTES   (7u * 256u)     // sectors 0-6: free-space map and the empty root.
#define ACORNDISC_DFS_BLANK_BYTES    (2u * 256u)     // sectors 0-1: the catalogue.

// ADFS "old map" blank as HDInit / the Acorn formatters leave it: FSM in sectors 0-1 (first free space
// at 7, the disc size in sectors, a disc id, the boot option, running-sum checksums) and the empty root
// directory in 2-6. Writes ACORNDISC_ADFS_BLANK_BYTES at dst. Title up to 19 characters.
void    AcornDisc_BlankAdfs(uint8_t *dst, uint32_t sectors, const char *title, uint8_t boot, uint32_t discId);
// DFS blank: the two catalogue sectors with the title, no files, the sector count and boot option 0.
void    AcornDisc_BlankDfs(uint8_t *dst, uint32_t sectors, const char *title);
// The ADFS map checksum: A = &FF, carry clear, ADC of bytes &FE down to &00.
uint8_t AcornDisc_MapSum(const uint8_t *sec);

// "ram:<size>[K|M][:<persist path>]": a disc held in PSRAM, optionally loaded from / saved to an SD file.
// True when the spec is a RAM disc; bytes (rounded to 256) and the path ("" when absent) returned.
bool    AcornDisc_ParseRam(const char *spec, uint32_t *bytes, char *persist, size_t persistLen);
// A title for a blank RAM disc: the persist file's base name without extension, else "RAMDISC".
void    AcornDisc_RamTitle(const char *persist, char *title, size_t len);

#endif // ACORNDISC_H
