/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            BBCJim.c
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - JIM paged expansion RAM on the 1 MHz bus, after Pi1MHz:
//                    page mode  : $FCFD = address bits 16-23, $FCFE = bits 8-15, $FCFF = bits 0-7 (the
//                                 low register is kept for completeness - the page is bits 8-23); the
//                                 selected 256-byte page is read and written at $FD00-$FDFF.
//                    byte mode  : (optional) $FC00-$FC02 = a 24-bit byte address (low, mid, high),
//                                 $FC03 = the byte there, the address stepping on after each access.
//                  Addresses wrap at the configured size. Backed by a PSRAM arena region, optionally
//                  filled from an SD file at boot. Nothing to virtualise beyond address arithmetic, so
//                  the handlers are plain FUNC entries. Included textually by M6502CPU.c.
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

#include "drivers/Acorn/BBCJim.h"
#include "psramArena.h"

#define JIM_SIZE_MIN_KB   64u
#define JIM_SIZE_MAX_KB   2048u
#define JIM_LOAD_CHUNK    8192u                   // one SD link burst (IPCF_MAX_PAYLOAD).

static struct
{
    uint8_t     enable;
    uint8_t     byteMode;
    uint32_t    sizeKB;
    char        initFile[112];
    t_M6502CPU *cpu;
    uint32_t    base;                  // RAM[] offset of the region.
    uint32_t    size;                  // bytes.
    uint32_t    page;                  // page-mode address bits 8-23 (from $FCFD/$FCFE); $FCFF latched below.
    uint8_t     pageLo;                // $FCFF as written (not part of the page address).
    uint32_t    bytePtr;               // byte-mode address.
    uint8_t     needLoad, evInit, evLoaded, loadOk;
    uint32_t    loaded;
    uint32_t    reads, writes;
} s_jim;

static inline uint8_t *__not_in_flash_func(jimPtr)(uint32_t addr)
{
    return (PSRAM_UNCACHED(&s_jim.cpu->_PSRAM->RAM[s_jim.base + (addr % s_jim.size)]));
}

static uint8_t *__not_in_flash_func(bbcJimFunc)(t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void) cpu;
    if (addr >= 0xFD00)                                                  // the page window.
    {
        uint8_t *p = jimPtr((s_jim.page << 8) | (addr & 0xFFu));
        if (read) { s_jim.reads++;  return ((uint8_t *)(uintptr_t) *p); }
        s_jim.writes++; *p = data;
        return (NULL);
    }
    switch (addr)
    {
        case 0xFCFD:
            if (read) return ((uint8_t *)(uintptr_t) ((s_jim.page >> 8) & 0xFFu));
            s_jim.page = (s_jim.page & 0x00FFu) | ((uint32_t) data << 8);
            break;
        case 0xFCFE:
            if (read) return ((uint8_t *)(uintptr_t) (s_jim.page & 0xFFu));
            s_jim.page = (s_jim.page & 0xFF00u) | data;
            break;
        case 0xFCFF:
            if (read) return ((uint8_t *)(uintptr_t) s_jim.pageLo);
            s_jim.pageLo = data;
            break;
        case 0xFC00: case 0xFC01: case 0xFC02:                           // byte mode: the address.
        {
            uint32_t sh = (uint32_t) (addr - 0xFC00) * 8u;
            if (read) return ((uint8_t *)(uintptr_t) ((s_jim.bytePtr >> sh) & 0xFFu));
            s_jim.bytePtr = (s_jim.bytePtr & ~(0xFFu << sh)) | ((uint32_t) data << sh);
            break;
        }
        case 0xFC03:                                                     // byte mode: the data, stepping on.
        {
            uint8_t *p = jimPtr(s_jim.bytePtr);
            s_jim.bytePtr = (s_jim.bytePtr + 1u) & 0x00FFFFFFu;
            if (read) { s_jim.reads++;  return ((uint8_t *)(uintptr_t) *p); }
            s_jim.writes++; *p = data;
            break;
        }
        default:
            if (read) return ((uint8_t *)(uintptr_t) 0xFF);
            break;
    }
    return (NULL);
}

void BBCJim_SetConfig(uint8_t enable, uint32_t sizeKB, const char *initFile, uint8_t byteMode)
{
    s_jim.enable   = enable;
    s_jim.byteMode = byteMode ? 1u : 0u;
    if (sizeKB < JIM_SIZE_MIN_KB) sizeKB = sizeKB ? JIM_SIZE_MIN_KB : 512u;
    if (sizeKB > JIM_SIZE_MAX_KB) sizeKB = JIM_SIZE_MAX_KB;
    s_jim.sizeKB = sizeKB;
    memset(s_jim.initFile, 0, sizeof(s_jim.initFile));
    if (initFile && initFile[0]) { strncpy(s_jim.initFile, initFile, sizeof(s_jim.initFile) - 1); }
}

void BBCJim_Remap(t_M6502CPU *cpu)
{
    if (!s_jim.enable)
        return;
    // $FC00-$FDFF (FRED and JIM) is physical until a device lives in it: promote it to a per-byte PTR
    // block, every other byte still the bus (the Winchester card does the same; whichever comes first).
    if (((cpu->_SRAM.membankPtr[0xFC00 / MEMORY_BLOCK_SIZE] >> 24) & MEMBANK_TYPE_PTR) == 0)
    {
        cpu->_SRAM.membankPtr[0xFC00 / MEMORY_BLOCK_SIZE] = (MEMBANK_TYPE_PTR << 24) | 0xFC00;
        for (uint32_t a = 0xFC00; a <= 0xFDFF; a++)
            cpu->_PSRAM->memPtr[a] = (MEMBANK_TYPE_PHYSICAL << 24) | a;
    }
    for (uint32_t a = 0xFD00; a <= 0xFDFF; a++)
    {
        cpu->_PSRAM->memPtr[a] = (MEMBANK_TYPE_FUNC << 24) | 0xFC00;
        M6502_SET_MEMIO(cpu, a, bbcJimFunc);
    }
    for (uint32_t a = 0xFCFD; a <= 0xFCFF; a++)
    {
        cpu->_PSRAM->memPtr[a] = (MEMBANK_TYPE_FUNC << 24) | 0xFC00;
        M6502_SET_MEMIO(cpu, a, bbcJimFunc);
    }
    if (s_jim.byteMode)
        for (uint32_t a = 0xFC00; a <= 0xFC03; a++)
        {
            cpu->_PSRAM->memPtr[a] = (MEMBANK_TYPE_FUNC << 24) | 0xFC00;
            M6502_SET_MEMIO(cpu, a, bbcJimFunc);
        }
}

void BBCJim_Init(t_M6502CPU *cpu)
{
    if (!s_jim.enable)
        return;
    s_jim.cpu  = cpu;
    s_jim.size = s_jim.sizeKB * 1024u;
    uint32_t at = PsramArena_Alloc(s_jim.size, "BBC-JIMRAM paged RAM");
    if (at == PSRAM_ARENA_FAIL)
    {
        debugf("BBC JIM: no PSRAM for %lu KB of paged RAM - interface disabled\n", (unsigned long) s_jim.sizeKB);
        s_jim.enable = 0;
        return;
    }
    s_jim.base = at;
    memset(PSRAM_UNCACHED(&cpu->_PSRAM->RAM[at]), 0, s_jim.size);
    s_jim.page = 0; s_jim.pageLo = 0; s_jim.bytePtr = 0;
    s_jim.needLoad = s_jim.initFile[0] ? 1u : 0u;
    BBCJim_Remap(cpu);
    s_jim.evInit = 1;
}

void BBCJim_HostReset(t_M6502CPU *cpu)
{
    (void) cpu;
    if (!s_jim.enable) return;
    s_jim.page = 0; s_jim.pageLo = 0; s_jim.bytePtr = 0;
}

uint8_t BBCJim_Enabled(void) { return (s_jim.enable); }

void BBCJim_Poll(t_M6502CPU *cpu)
{
    (void) cpu;
    if (!s_jim.enable)
        return;
    if (s_jim.evInit)
    {
        s_jim.evInit = 0;
        debugf("BBC JIM: %lu KB paged RAM on the 1 MHz bus - pages at $FD00-$FDFF selected by $FCFD/$FCFE%s%s%s\n",
               (unsigned long) s_jim.sizeKB, s_jim.byteMode ? ", byte mode at $FC00-$FC03" : "",
               s_jim.initFile[0] ? ", loading " : "", s_jim.initFile[0] ? s_jim.initFile : "");
    }
    if (s_jim.evLoaded)
    {
        s_jim.evLoaded = 0;
        if (s_jim.loadOk) debugf("BBC JIM: '%s' loaded (%lu bytes)\n", s_jim.initFile, (unsigned long) s_jim.loaded);
        else              debugf("BBC JIM: '%s' not loaded (%s) - the RAM starts zeroed\n", s_jim.initFile, s_jim.loaded ? "read failed part way" : "missing or empty");
    }
}

// Core 0 main loop: the init image, once the SD link is up (the file reads block - never on the emulation core).
void BBCJim_Core0Service(void)
{
    if (!s_jim.enable)
        return;
    if (s_jim.needLoad && g_servicesReady)
    {
        s_jim.needLoad = 0;
        uint32_t size = 0; bool isDir = false;
        s_jim.loadOk = 0; s_jim.loaded = 0;
        if (ESP_fileSize(s_jim.initFile, &size, &isDir) && !isDir && size > 0)
        {
            if (size > s_jim.size) size = s_jim.size;
            uint32_t pos = 0;
            while (pos < size)
            {
                uint32_t n = size - pos; if (n > JIM_LOAD_CHUNK) n = JIM_LOAD_CHUNK;
                if (ESP_readFileAt(s_jim.initFile, pos, PSRAM_UNCACHED(&s_jim.cpu->_PSRAM->RAM[s_jim.base + pos]), n) != (int) n)
                    break;
                pos += n;
                watchdog_update();
            }
            s_jim.loaded = pos; s_jim.loadOk = (pos == size) ? 1u : 0u;
        }
        s_jim.evLoaded = 1;
    }
}

void BBCJim_DbgStatus(void)
{
    if (!s_jim.enable) { debugf("BBC JIM: interface not enabled\n"); return; }
    debugf("BBC JIM: %lu KB at PSRAM 0x%06lX, page $%04X (window $FD00 = byte $%06lX), byte-mode pointer $%06lX%s, %lu reads %lu writes%s%s\n",
           (unsigned long) s_jim.sizeKB, (unsigned long) s_jim.base, (unsigned) s_jim.page, (unsigned long) ((s_jim.page << 8) % s_jim.size),
           (unsigned long) s_jim.bytePtr, s_jim.byteMode ? "" : " (byte mode off)", (unsigned long) s_jim.reads, (unsigned long) s_jim.writes,
           s_jim.initFile[0] ? ", init " : "", s_jim.initFile);
}
