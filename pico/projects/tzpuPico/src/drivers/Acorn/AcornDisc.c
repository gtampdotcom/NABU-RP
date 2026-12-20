/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            AcornDisc.c
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - Acorn disc image helpers (see AcornDisc.h). Included textually
//                  by M6502CPU.c like the other Acorn drivers.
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

#include "drivers/Acorn/AcornDisc.h"

uint8_t AcornDisc_MapSum(const uint8_t *sec)
{
    uint32_t a = 0xFF;
    for (int i = 0xFE; i >= 0; i--) a = (a & 0xFFu) + sec[i] + (a >> 8);
    return ((uint8_t) (a & 0xFFu));
}

void AcornDisc_BlankAdfs(uint8_t *dst, uint32_t sectors, const char *title, uint8_t boot, uint32_t discId)
{
    uint8_t *s0 = dst, *s1 = dst + 256, *dir = dst + 512;
    memset(dst, 0, ACORNDISC_ADFS_BLANK_BYTES);
    if (sectors > 0x200000u) sectors = 0x200000u;
    s0[0] = 7; s0[1] = 0; s0[2] = 0;                                              // first free space: after the root.
    s0[0xFC] = (uint8_t) sectors; s0[0xFD] = (uint8_t) (sectors >> 8); s0[0xFE] = (uint8_t) (sectors >> 16);
    s0[0xFF] = AcornDisc_MapSum(s0);
    uint32_t freeLen = sectors > 7u ? sectors - 7u : 0u;
    s1[0] = (uint8_t) freeLen; s1[1] = (uint8_t) (freeLen >> 8); s1[2] = (uint8_t) (freeLen >> 16);
    s1[0xFB] = (uint8_t) discId; s1[0xFC] = (uint8_t) (discId >> 8);               // disc id.
    s1[0xFD] = (uint8_t) (boot & 3);                                               // *OPT 4 boot option.
    s1[0xFE] = 3;                                                                  // one map entry.
    s1[0xFF] = AcornDisc_MapSum(s1);
    dir[0] = 0; memcpy(dir + 1, "Hugo", 4); dir[5] = 0;                            // empty root: sequence 0, no entries.
    dir[0x4CC] = '$'; dir[0x4CD] = 0x0D;                                           // directory name.
    dir[0x4D6] = 2; dir[0x4D7] = 0; dir[0x4D8] = 0;                                // parent = itself (sector 2).
    {
        size_t n = title ? strlen(title) : 0;
        while (n && title[n - 1] == ' ') n--;
        if (n > 19) n = 19;
        if (n == 0) { title = "$"; n = 1; }
        for (size_t i = 0; i < 19; i++)
            dir[0x4D9 + i] = (i < n) ? (uint8_t) title[i] : (i == n ? 0x0D : 0x00);
    }
    dir[0x4FA] = 0; memcpy(dir + 0x4FB, "Hugo", 4); dir[0x4FF] = 0;
}

void AcornDisc_BlankDfs(uint8_t *dst, uint32_t sectors, const char *title)
{
    memset(dst, 0, ACORNDISC_DFS_BLANK_BYTES);
    size_t n = title ? strlen(title) : 0;
    if (n > 12) n = 12;
    for (size_t i = 0; i < 12; i++)
    {
        uint8_t c = (i < n) ? (uint8_t) title[i] : 0x20;                           // DFS pads the title with spaces.
        if (i < 8) dst[i] = c; else dst[256 + i - 8] = c;
    }
    if (sectors > 0x3FFu) sectors = 0x3FFu;                                        // 10-bit sector count.
    dst[256 + 4] = 0x00;                                                           // cycle number.
    dst[256 + 5] = 0x00;                                                           // no files.
    dst[256 + 6] = (uint8_t) ((sectors >> 8) & 3u);                                // boot option 0, sectors high.
    dst[256 + 7] = (uint8_t) sectors;
}

bool AcornDisc_ParseRam(const char *spec, uint32_t *bytes, char *persist, size_t persistLen)
{
    if (persist && persistLen) persist[0] = '\0';
    if (bytes) *bytes = 0;
    if (!spec || strncasecmp(spec, "ram:", 4) != 0)
        return (false);
    const char *p = spec + 4;
    char *end = NULL;
    unsigned long v = strtoul(p, &end, 10);
    if (end == p) return (false);
    uint32_t b;
    if (*end == 'M' || *end == 'm')      { b = (uint32_t) v * 1024u * 1024u; end++; }
    else if (*end == 'K' || *end == 'k') { b = (uint32_t) v * 1024u; end++; }
    else                                 b = (uint32_t) v * 1024u;                 // a bare number is KB.
    if (*end == 'B' || *end == 'b') end++;
    if (*end == ':' && end[1] && persist && persistLen)
    {
        strncpy(persist, end + 1, persistLen - 1);
        persist[persistLen - 1] = '\0';
    }
    b = (b + 255u) & ~255u;
    if (bytes) *bytes = b;
    return (b != 0);
}

void AcornDisc_RamTitle(const char *persist, char *title, size_t len)
{
    if (!len) return;
    title[0] = '\0';
    if (persist && persist[0])
    {
        const char *base = strrchr(persist, '/');
        base = base ? base + 1 : persist;
        size_t n = strlen(base);
        const char *dot = strrchr(base, '.');
        if (dot && dot > base) n = (size_t) (dot - base);
        if (n >= len) n = len - 1;
        if (n > 19) n = 19;
        memcpy(title, base, n); title[n] = '\0';
    }
    if (!title[0]) { strncpy(title, "RAMDISC", len - 1); title[len - 1] = '\0'; }
}
