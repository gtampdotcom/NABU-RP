/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            dbgsh.c
// Created:         May 2026
// Author(s):       Philip Smart
// Description:     Debug command shell on USB CDC channel 1.
//                  Provides an interactive debug shell for inspecting Z80 CPU state, memory,
//                  I/O mappings and system status via the second USB serial port.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         May 2026 v1.0 - Initial write.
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

#ifdef INCLUDE_DBGSH

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "pico/stdlib.h"
#include "pico/time.h"
#include "hardware/clocks.h"
#include "hardware/vreg.h"
#include "hardware/watchdog.h"
#include "hardware/structs/pio.h"
#include "hardware/pio.h"
#include "hardware/xip_cache.h"  // For xip_cache_invalidate_all()
#include "psramArena.h"         // the psram verb: the driver buffers' arena map; the shell's own buffers.
#include "intercore.h"          // PSRAM_UNCACHED for those buffers.
#include <tusb.h>
#include "cpu.h"
#include "flash_ram.h"
#include "usb_bridge.h"
#include "ESP.h"
#include "FSPI.h"         // 'ipcstat': the SPI transaction timing.
#include "dbgsh.h"
#include "pcprof.h"     // 'pcprof': the shared Core-1 PC sampler.
#ifdef TARGET_CPU_M6502
#include "M6502dis.h"     // 6502 disassembler / assembler, reached through the CPU ops table.
#include "M6502.pio.h"    // M6502_PIN_* — the reset pin reported in the ops table.
#ifdef INCLUDE_ACORN_DRIVERS
#include "drivers/Acorn/BBCModelB.h"   // 'bbc' forensics command.
#include "drivers/Acorn/BBCCMT.h"
#include "drivers/Acorn/BBCMMC.h"
#include "drivers/Acorn/BBCFDC.h"
#include "drivers/Acorn/BBCNet.h"
#include "drivers/Acorn/BBCSCSI.h"
#include "drivers/Acorn/BBCJim.h"
#include "drivers/Acorn/BBCPrinter.h"
#include "drivers/Acorn/BBCRS423.h"
#include "drivers/Acorn/BBCTeletext.h"
#include "drivers/Acorn/BBCVirt.h"   // 'bbc virt': the BBC-B driver's VIRTUAL mode.
#endif
#ifdef INCLUDE_APPLE_DRIVERS
#include "drivers/Apple/AppleACI.h"  // 'aci': the Apple I virtual cassette interface.
#endif
#elif defined(TARGET_CPU_M6809)
#include "M6809dis.h"     // 6809 / 6309 disassembler / assembler, reached through the CPU ops table.
#else
#include "z80.pio.h"      // Z80_PIN_* — the reset pin reported in the ops table.
#endif

#define DBGSH_DIRBUF_SIZE    4096u
#define DBGSH_HISTSTORE_SIZE ((uint32_t) DBGSH_HIST_SIZE * (DBGSH_LINE_MAX + 1))
#define DBGSH_CC_BINS        200u
#define DBGSH_ALIGN4(n)      (((n) + 3u) & ~3u)
#ifdef TARGET_CPU_M6502
// Shell state and its big scratch buffers live in the PSRAM arena, taken on the first poll after the
// persona has set the arena up (the shell is dormant until then, a few hundred ms at boot): ~10 KB of
// on-chip RAM the 6502 debug image could not spare (it stood at 99.99%). 'shell' keeps its plain name
// for the many uses below. A new arena generation (persona re-init) re-takes and re-initialises them.
static t_DbgShell *s_shellPtr;
#define shell (*s_shellPtr)
static char       *s_dirBuf;                 // 'ls': the directory listing from the ESP32.
static char       *s_histStore;              // history save text.
static uint32_t   *s_ccHistHi, *s_ccHistLo;  // 'clkcap' run-length histograms.
static uint32_t    s_arenaGen;               // the arena generation the buffers belong to.
static uint8_t     s_shellRefused;
#else
// Z80 models: no PSRAM arena (it is the 6502 drivers' allocator), so static - in PSRAM, as the 6502's are, since
// SRAM is full (the plugins' overlay). Not cleared at load: dbgshShellReset clears the shell, the rest is filled
// before it is read. PSRAM is up before dbgshInit.
#ifndef BUILD_SIM
#define DBGSH_PSRAM __attribute__((section(".psram.dbgsh")))
#else
#define DBGSH_PSRAM
#endif
static t_DbgShell  shell DBGSH_PSRAM;
static char        s_dirBufStatic[DBGSH_DIRBUF_SIZE] DBGSH_PSRAM;
static char        s_histStoreStatic[DBGSH_HISTSTORE_SIZE] DBGSH_PSRAM;
static uint32_t    s_ccHistStatic[2u * DBGSH_CC_BINS] DBGSH_PSRAM;
static char       *s_dirBuf    = s_dirBufStatic;
static char       *s_histStore = s_histStoreStatic;
static uint32_t   *s_ccHistHi __attribute__((unused)) = &s_ccHistStatic[0], *s_ccHistLo __attribute__((unused)) = &s_ccHistStatic[DBGSH_CC_BINS];
#endif

// Forward declarations — defined further down.
typedef uint8_t (*t_disReadFn)(t_CPU *cpu, uint16_t addr);
static int disasmOne(t_CPU *cpu, uint16_t addr, char *buf, int bufLen);

// Mnemonic descriptions in disassembly output ('disdesc' toggles): pads the disassembled line
// and appends "; <what the instruction does>" when the CPU provides a lookup. Default ON - it
// costs nothing outside the debug shell display paths.
static uint8_t g_disDesc = 1;
static void disAppendDesc(char *buf, int bufLen)
{
    if (!g_disDesc || !cpuOps->mnemonicDesc)
        return;
    const char *desc = cpuOps->mnemonicDesc(buf);
    if (!desc)
        return;
    int len = (int) strlen(buf);
    while (len < 22 && len < bufLen - 1)        // the comment column: 8 beyond the longest common operand form.
        buf[len++] = ' ';
    snprintf(buf + len, (size_t) (bufLen - len), "; %s", desc);
}
static uint8_t disReadMapped(t_CPU *cpu, uint16_t addr);
static void histSave(void);
static void histRestore(void);
// g_disRead: set before calling disasmOne to select memory source.
// Defaults to disReadVirtual; declared as static below with the read functions.
static t_disReadFn g_disRead;

// Read from captured instruction bytes — zero bus activity.
// Set g_disCapturePC and g_disCaptureBytes before using as g_disRead.
static uint16_t g_disCapturePC;
static uint8_t  g_disCaptureBytes[4];
static uint8_t  g_disCaptureLen;
static uint8_t disReadCapture(t_CPU *cpu, uint16_t addr)
{
    int idx = (uint16_t)(addr - g_disCapturePC);
    if (idx < g_disCaptureLen && idx < 4)
        return g_disCaptureBytes[idx];
    return 0x00;
}

// ---------------------------------------------------------------------------
// Shell I/O helpers
// ---------------------------------------------------------------------------

// Write a string to the shell CDC channel.
// Non-blocking: if the TX buffer is full and the host is not reading,
// data is dropped rather than blocking the main loop (which would
// starve the watchdog and cause a reset).
static void shWrite(const char *str, int len)
{
    int sent = 0;
    int retries = 0;
    const int maxRetries = 5000;

#ifndef BUILD_SIM
    watchdog_hw->scratch[6] = 0xD5;   // dbgsh: shWrite entry (hang forensics).
#endif
    while (sent < len && retries < maxRetries)
    {
#ifndef BUILD_SIM
        watchdog_hw->scratch[6] = 0xD6;   // dbgsh: shWrite flush/tud_task loop.
#endif
        tud_cdc_n_write_flush(DBGSH_CHANNEL);
        tud_task();

        int avail = (int) tud_cdc_n_write_available(DBGSH_CHANNEL);
        if (avail <= 0)
        {
            retries++;
            continue;
        }
        retries = 0;
        int chunk = (len - sent) < avail ? (len - sent) : avail;
        int n = (int) tud_cdc_n_write(DBGSH_CHANNEL, str + sent, (uint32_t) chunk);
        sent += n;
    }
    tud_cdc_n_write_flush(DBGSH_CHANNEL);
#ifndef BUILD_SIM
    watchdog_hw->scratch[6] = 0xD7;   // dbgsh: shWrite done.
#endif
}

// Print a string to the shell channel (null-terminated).
static void shPuts(const char *str)
{
    shWrite(str, (int) strlen(str));
}

// Printf to the shell channel.  Uses a static buffer — not reentrant, but
// the shell is single-threaded on Core 0 so that is fine.
static void shPrintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void shPrintf(const char *fmt, ...)
{
    // The shell keeps the libc vsnprintf deliberately: its tables are laid out with left-aligned
    // fields (%-12s and friends) and it prints long long, neither of which dbg_vsnprintf supports.
    // What mattered was never which formatter, but that nothing else could be inside it at the same
    // time - the buffer here is static, and pico_printf was being entered concurrently by the core 0
    // logging path.  Taking debugMutex fixes both.  The lock covers formatting only: shWrite() can
    // block on USB and must not hold the log mutex while it does.
    static char buf[DBGSH_OUT_MAX];
    va_list     ap;
    int         len;

    if (debugMutexReady)
        mutex_enter_blocking(&debugMutex);

    va_start(ap, fmt);
    len = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    if (debugMutexReady)
        mutex_exit(&debugMutex);

    if (len > 0)
        shWrite(buf, len < (int) sizeof(buf) ? len : (int) sizeof(buf) - 1);
}

// Flush output — call during long dumps to keep USB responsive.
static void shFlush(void)
{
    tud_cdc_n_write_flush(DBGSH_CHANNEL);
    tud_task();
    pollUSBtoUART();
}

// ---------------------------------------------------------------------------
// Argument parsing helpers
// ---------------------------------------------------------------------------

// Parse a hex or decimal integer from string.  Supports 0x prefix for hex,
// plain hex digits, or decimal.  Returns 0 on failure.
static uint32_t parseAddr(const char *s)
{
    if (s == NULL || *s == '\0')
        return 0;
    return (uint32_t) strtoul(s, NULL, 0);
}

// Check whether a host (RP2350) address is in a readable memory region.
// Returns true if the address is safe to dereference.
static bool hostAddrReadable(uint32_t addr)
{
    // Boot ROM: 0x00000000 – 0x00007FFF (32 KB)
    if (addr <= 0x00007FFF)
        return true;
    // Flash XIP: 0x10000000 – 0x10FFFFFF (16 MB)
    if (addr >= 0x10000000 && addr <= 0x10FFFFFF)
        return true;
    // PSRAM QMI: 0x11000000 – 0x117FFFFF (8 MB)
    if (addr >= 0x11000000 && addr <= 0x117FFFFF)
        return true;
    // SRAM: 0x20000000 – 0x20081FFF (520 KB, 10 banks)
    if (addr >= 0x20000000 && addr <= 0x20081FFF)
        return true;
    // APB peripherals: 0x40000000 – 0x40FFFFFF
    if (addr >= 0x40000000 && addr <= 0x40FFFFFF)
        return true;
    // AHB-lite peripherals (PIO, USB, DMA, etc.): 0x50000000 – 0x501FFFFF
    if (addr >= 0x50000000 && addr <= 0x501FFFFF)
        return true;
    // SIO (core-local): 0xD0000000 – 0xD000FFFF
    if (addr >= 0xD0000000 && addr <= 0xD000FFFF)
        return true;
    // PPB (ARM system, NVIC, SCB, etc.): 0xE0000000 – 0xE00FFFFF
    if (addr >= 0xE0000000 && addr <= 0xE00FFFFF)
        return true;
    return false;
}

// Tokenize a line into argc/argv.  Modifies lineBuf in place.
static int tokenize(char *line, char **argv, int maxArgs)
{
    int argc = 0;

    while (*line && argc < maxArgs)
    {
        // Skip whitespace.
        while (*line == ' ' || *line == '\t')
            line++;
        if (*line == '\0')
            break;
        argv[argc++] = line;
        // Advance to next whitespace.
        while (*line && *line != ' ' && *line != '\t')
            line++;
        if (*line)
            *line++ = '\0';
    }
    return argc;
}

// ---------------------------------------------------------------------------
// Command: help
// ---------------------------------------------------------------------------
// Forward-declare the command table so help can reference it.
static const t_DbgShCmd cmdTable[];
static const int cmdTableSize;

static void cmdHelp(t_CPU *cpu, int argc, char **argv)
{
    (void) cpu;
    (void) argc;
    (void) argv;

    shPrintf("\r\nAvailable commands (%s):\r\n", cpuOps->name);
    for (int i = 0; i < cmdTableSize; i++)
    {
        shPrintf("  %-10s %s\r\n", cmdTable[i].name, cmdTable[i].help);
    }
    shPuts("\r\nAbbreviations: type any unique prefix (e.g. 'ste'=step, 'sta'=status,\r\n");
    shPuts("'dis'=disassemble); an ambiguous prefix lists the matches.\r\n");
    shPuts("Quick keys: c=cont  s=step  g=go  b=break  r=regs  h=hold\r\n");
}

// ---------------------------------------------------------------------------
// Command: regs — dump the CPU registers
// ---------------------------------------------------------------------------
// Render a flags byte using the active CPU's flag letters (MSB first). A letter is shown when the
// bit is set and '-' when it is clear, so the width is always 8 and columns line up between CPUs.
static void formatFlags(uint8_t f, char *buf)
{
    for (int i = 0; i < 8; i++)
        buf[i] = (f & (1u << (7 - i))) ? cpuOps->flagNames[i] : '-';
    buf[8] = '\0';
}

static void cmdRegs(t_CPU *cpu, int argc, char **argv)
{
    (void) argc;
    (void) argv;

    if (!cpu)
    {
        shPuts("CPU not initialised.\r\n");
        return;
    }

    // The register file is the most CPU-specific thing there is, so the dump lives in the ops table.
    cpuOps->regsDump(cpu);
}

#ifdef TARGET_CPU_Z80
// Z80 register dump — reached through cpuOps->regsDump.
static void z80RegsDump(t_CPU *cpu)
{
    Z80 *z = &cpu->_Z80;
    shPuts("\r\n--- Z80 Registers ---\r\n");
    shPrintf("  AF=%04X   BC=%04X   DE=%04X   HL=%04X\r\n",
             z->af.uint16_value, z->bc.uint16_value,
             z->de.uint16_value, z->hl.uint16_value);
    shPrintf("  AF'=%04X  BC'=%04X  DE'=%04X  HL'=%04X\r\n",
             z->af_.uint16_value, z->bc_.uint16_value,
             z->de_.uint16_value, z->hl_.uint16_value);
    shPrintf("  IX=%04X   IY=%04X   SP=%04X   PC=%04X\r\n",
             z->ix_iy[0].uint16_value, z->ix_iy[1].uint16_value,
             z->sp.uint16_value, z->pc.uint16_value);
    shPrintf("  I=%02X  R=%02X  IM=%d  IFF1=%d  IFF2=%d\r\n",
             z->i, (z->r7 & 0x80) | (z->r & 0x7F), z->im, z->iff1, z->iff2);

    // Decode flags.
    uint8_t f = z->af.uint8_values.at_0;
    shPrintf("  Flags: %c%c%c%c%c%c%c%c\r\n",
             (f & Z80_SF) ? 'S' : '-', (f & Z80_ZF) ? 'Z' : '-',
             (f & Z80_YF) ? 'Y' : '-', (f & Z80_HF) ? 'H' : '-',
             (f & Z80_XF) ? 'X' : '-', (f & Z80_PF) ? 'P' : '-',
             (f & Z80_NF) ? 'N' : '-', (f & Z80_CF) ? 'C' : '-');
    shPrintf("  HALT=%d  MEMPTR=%04X  cycles=%lu\r\n",
             z->halt_line, z->memptr.uint16_value, (unsigned long) z->cycles);
}
#endif  // TARGET_CPU_Z80

// ---------------------------------------------------------------------------
// Command: dm — dump memory
//   dm [addr] [len]            — auto: follows Z80 memory map
//   dm p <addr> [len]          — force physical host (Z80 bus)
//   dm v <addr> [len]          — Z80 banked memory held in PSRAM (bits 23:16 = bank, 15:0 = offset).
//                                 NOT a PSRAM address - see 'r' for that.
//   dm r <addr> [len]          — raw RP2350 address (PSRAM 0x11000000-0x117FFFFF, SRAM 0x20000000+)
// ---------------------------------------------------------------------------
static void cmdDm(t_CPU *cpu, int argc, char **argv)
{
    if (!cpu)
    {
        shPuts("CPU not initialised.\r\n");
        return;
    }

    if (argc < 2)
    {
        shPuts("Usage: dm [p|f|v|r] <addr> [len]\r\n");
        shPrintf("  (none) = auto (follow %s memory map via read)\r\n", cpuOps->name);
        shPuts("  p = physical read (/MREQ+/RD), f = physical fetch (/M1+/MREQ+/RD)\r\n");
        shPrintf("  v = %s banked memory, addressed bank<<16|offset (it lives in PSRAM, but this is NOT\r\n", cpuOps->name);
        shPuts("      a PSRAM address - 1178D000 means bank 17, offset 8D00)\r\n");
        shPuts("  r = raw RP2350 address: PSRAM 0x11000000-0x117FFFFF, SRAM 0x20000000+\r\n");
        return;
    }

    // Parse optional type override.
    int argIdx = 1;
    char type = 'a';  // 'a' = auto
    if (argv[1][1] == '\0')
    {
        char c = (char) tolower((unsigned char) argv[1][0]);
        if (c == 'p' || c == 'h') { type = 'p'; argIdx++; }
        else if (c == 'f')        { type = 'f'; argIdx++; }
        else if (c == 'v')        { type = 'v'; argIdx++; }
        else if (c == 'r')        { type = 'r'; argIdx++; }
    }

    if (argIdx >= argc)
    {
        shPuts("Usage: dm [p|v|r] <addr> [len]\r\n");
        return;
    }

    uint32_t fullAddr = parseAddr(argv[argIdx++]);
    uint32_t len = (argIdx < argc) ? parseAddr(argv[argIdx]) : 0x100;
    if (len == 0)
        len = 0x100;

    // For RP2350 address space, validate the range.
    if (type == 'r')
    {
        if (!hostAddrReadable(fullAddr) || !hostAddrReadable(fullAddr + len - 1))
        {
            shPrintf("Address range %08lX-%08lX is not in a readable RP2350 region.\r\n",
                     (unsigned long) fullAddr, (unsigned long)(fullAddr + len - 1));
            shPuts("Valid: ROM(0-7FFF) Flash(10000000) PSRAM(11000000) SRAM(20000000)\r\n");
            return;
        }
    }

    // An address inside the RP2350's own map asked for in a Z80 mode is virtually always a mistake: the
    // Z80 modes take bank<<16|offset, so 0x1178D000 quietly becomes bank 0x11 offset 0x8D00 rather than
    // PSRAM.  Point at the mode that does what was meant instead of silently dumping the wrong memory.
    if (type != 'r' && fullAddr >= 0x11000000)
    {
        shPrintf("Note: %08lX is an RP2350 address (PSRAM 0x11000000-0x117FFFFF, SRAM 0x20000000+).\r\n"
                 "      This is '%c' mode, which reads bank %lu offset %04lX of the Z80's space.\r\n"
                 "      Use 'dm r %08lX ...' for the RP2350 address itself.\r\n",
                 (unsigned long) fullAddr, type, (unsigned long) ((fullAddr >> 16) & 0xFF),
                 (unsigned long) (fullAddr & 0xFFFF), (unsigned long) fullAddr);
    }

    // Auto-hold for all modes except RP2350 address space.
    bool autoHeld = false;
    if (type != 'r' && !cpu->hold)
    {
        cpu->hold = true;
        int timeout = 3000;
        while (!cpu->holdAck && timeout > 0) { sleep_ms(1); timeout--; }
        if (cpu->holdAck)
            autoHeld = true;
        else
            cpu->hold = false;
    }

    // Determine read address and label.
    uint16_t z80Addr = (uint16_t)(fullAddr & 0xFFFF);
    const char *label;
    if (type == 'r')
    {
        label = "RP2350";
    }
    else if (type == 'p')
    {
        label = "physical(read)";
    }
    else if (type == 'f')
    {
        label = "physical(fetch)";
    }
    else if (type == 'v')
    {
        uint8_t bank = (uint8_t)((fullAddr >> 16) & 0xFF);
        if (bank > 0)
        {
            shPrintf("\r\nDump virtual bank %d %04X:%04X:\r\n", bank, z80Addr, (uint16_t)(z80Addr + len - 1));
            label = NULL;  // already printed
        }
        else
            label = "virtual";
    }
    else
    {
        label = "mapped";
    }
    if (label && type == 'r')
    {
        // RP2350 address space (PSRAM 0x11000000-0x117FFFFF, SRAM 0x20000000+) is FLAT - showing a 16-bit
        // slice of it in the header, as the Z80 modes do, reads as a bank offset and invites the mistake of
        // dumping virtual bank 0x1178 when what was meant was PSRAM 0x1178xxxx.
        shPrintf("\r\nDump %s %08lX:%08lX:\r\n", label, (unsigned long) fullAddr,
                 (unsigned long) (fullAddr + len - 1));
    }
    else if (label)
        shPrintf("\r\nDump %s %04X:%04X:\r\n", label, z80Addr, (uint16_t)(z80Addr + len - 1));

    for (uint32_t off = 0; off < len; off += 16)
    {
        uint16_t lineAddr = (uint16_t)(z80Addr + off);
        if (type == 'r')
            shPrintf("%08lX  ", (unsigned long)(fullAddr + off));
        else
            shPrintf("%04X  ", lineAddr);

        uint8_t line[16];
        int lineLen = ((len - off) < 16) ? (int)(len - off) : 16;
        for (int i = 0; i < lineLen; i++)
        {
            uint8_t b;
            if (type == 'r')
            {
                b = *(volatile uint8_t *)(fullAddr + off + (uint32_t) i);
            }
            else if (type == 'p')
            {
                b = gpio_get(cpuOps->resetPin) ? cpuOps->readPhysicalMem(cpu, (uint16_t)(lineAddr + i)) : 0xFF;
            }
            else if (type == 'f')
            {
                b = gpio_get(cpuOps->resetPin) ? cpuOps->fetchPhysicalMem(cpu, (uint16_t)(lineAddr + i)) : 0xFF;
            }
            else if (type == 'v')
            {
                uint32_t psAddr = (fullAddr & 0x00FF0000) | (uint16_t)(lineAddr + i);
                b = CPU_PSRAM(cpu)->RAM[psAddr % (MEMORY_PAGE_BANKS * MEMORY_PAGE_SIZE)];
            }
            else
            {
                b = disReadMapped(cpu, (uint16_t)(lineAddr + i));
            }
            line[i] = b;
            shPrintf("%02X ", b);
        }
        for (int i = lineLen; i < 16; i++)
            shPuts("   ");

        shPuts(" |");
        for (int i = 0; i < lineLen; i++)
        {
            char c = (line[i] >= 0x20 && line[i] <= 0x7E) ? (char) line[i] : '.';
            shWrite(&c, 1);
        }
        shPuts("|\r\n");

        // DRAM refresh: non-fetch physical reads don't include a refresh cycle.
        // Call refreshDRAM periodically to prevent DRAM decay during large dumps.
        if (type != 'f' && type != 'v' && type != 'r' && gpio_get(cpuOps->resetPin))
            cpuOps->refreshDRAM(cpu);

        if ((off & 0xFF) == 0)
        {
            shFlush();
            watchdog_update();
        }
    }

    if (autoHeld)
        cpu->hold = false;
}

// ---------------------------------------------------------------------------
// Command: search — search memory for hex or ASCII pattern
//   search [p|v] <start> <end> <hex bytes...>
//   search [p|v] <start> <end> "ASCII string"
//
// Memory modes:
//   (none) = auto (follow Z80 memory map via membankPtr, same as dm default)
//   p      = physical read (/MREQ+/RD)
//   v      = virtual PSRAM (bank 0)
//
// Pattern: hex bytes (e.g. ED 4D) or a quoted ASCII string (e.g. "HELLO").
// Reports all matches with address and surrounding context.
// ---------------------------------------------------------------------------
static void cmdSearch(t_CPU *cpu, int argc, char **argv)
{
    if (!cpu)
    {
        shPuts("CPU not initialised.\r\n");
        return;
    }

    if (argc < 4)
    {
        shPuts("Usage: search [p|v] <start> <end> <pattern>\r\n");
        shPuts("  Pattern: hex bytes (ED 4D 00) or \"ASCII string\"\r\n");
        shPuts("  p = physical, v = virtual PSRAM, default = mapped\r\n");
        return;
    }

    // Parse optional type.
    int argIdx = 1;
    char type = 'a';
    if (argv[1][1] == '\0')
    {
        char c = (char) tolower((unsigned char) argv[1][0]);
        if (c == 'p') { type = 'p'; argIdx++; }
        else if (c == 'v') { type = 'v'; argIdx++; }
    }

    if (argIdx + 2 >= argc)
    {
        shPuts("Usage: search [p|v] <start> <end> <pattern>\r\n");
        return;
    }

    uint16_t start = (uint16_t) parseAddr(argv[argIdx++]);
    uint16_t end   = (uint16_t) parseAddr(argv[argIdx++]);
    if (end < start)
    {
        shPuts("End address must be >= start.\r\n");
        return;
    }

    // Build pattern from remaining arguments.
    uint8_t pattern[32];
    int patLen = 0;

    // Check if first pattern arg is a quoted string.
    if (argv[argIdx][0] == '"')
    {
        // Concatenate all remaining args back into one string (they were split by spaces).
        for (int i = argIdx; i < argc && patLen < (int)sizeof(pattern); i++)
        {
            const char *s = argv[i];
            // Skip leading quote on first arg.
            if (i == argIdx && *s == '"') s++;
            for (; *s && patLen < (int)sizeof(pattern); s++)
            {
                // Stop at closing quote.
                if (*s == '"') goto patDone;
                pattern[patLen++] = (uint8_t)*s;
            }
            // Re-insert space between args (they were split by tokenizer).
            if (i + 1 < argc && patLen < (int)sizeof(pattern))
                pattern[patLen++] = ' ';
        }
    }
    else
    {
        // Hex bytes.
        for (int i = argIdx; i < argc && patLen < (int)sizeof(pattern); i++)
            pattern[patLen++] = (uint8_t) strtoul(argv[i], NULL, 16);
    }
patDone:

    if (patLen == 0)
    {
        shPuts("Empty pattern.\r\n");
        return;
    }

    shPrintf("Searching %s %04X-%04X for %d-byte pattern: ",
             type == 'p' ? "physical" : type == 'v' ? "virtual" : "mapped",
             start, end, patLen);
    for (int i = 0; i < patLen; i++)
        shPrintf("%02X ", pattern[i]);
    shPuts("\r\n");

    // Auto-hold for physical/mapped access.
    bool autoHeld = false;
    if (type != 'v' && !cpu->hold)
    {
        cpu->hold = true;
        int timeout = 3000;
        while (!cpu->holdAck && timeout > 0) { sleep_ms(1); timeout--; }
        if (cpu->holdAck)
            autoHeld = true;
        else
            cpu->hold = false;
    }

    // Search loop.
    int matches = 0;
    uint32_t range = (uint32_t)(end - start) + 1;

    for (uint32_t off = 0; off + (uint32_t)patLen <= range; off++)
    {
        uint16_t addr = (uint16_t)(start + off);

        // Read and compare pattern bytes.
        bool match = true;
        for (int i = 0; i < patLen && match; i++)
        {
            uint8_t b;
            uint16_t a = (uint16_t)(addr + i);
            if (type == 'p')
                b = gpio_get(38) ? cpuOps->readPhysicalMem(cpu, a) : 0xFF;
            else if (type == 'v')
                b = CPU_PSRAM(cpu)->RAM[a];
            else
                b = disReadMapped(cpu, a);

            if (b != pattern[i])
                match = false;
        }

        if (match)
        {
            // Show match with 8 bytes of context before and after.
            int ctx = 8;
            int ctxStart = (int)addr - ctx;
            if (ctxStart < (int)start) ctxStart = (int)start;
            int ctxEnd = (int)addr + patLen + ctx;
            if (ctxEnd > (int)end + 1) ctxEnd = (int)end + 1;

            shPrintf("  %04X: ", addr);
            for (int a = ctxStart; a < ctxEnd; a++)
            {
                uint8_t b;
                if (type == 'p')
                    b = gpio_get(38) ? cpuOps->readPhysicalMem(cpu, (uint16_t)a) : 0xFF;
                else if (type == 'v')
                    b = CPU_PSRAM(cpu)->RAM[(uint16_t)a];
                else
                    b = disReadMapped(cpu, (uint16_t)a);

                // Mark pattern bytes with brackets.
                if (a == (int)addr)
                    shPuts("[");
                shPrintf("%02X", b);
                if (a == (int)addr + patLen - 1)
                    shPuts("]");
                else
                    shPuts(" ");
            }
            shPuts("\r\n");
            matches++;

            if (matches >= 64)
            {
                shPuts("  ... (max 64 matches shown)\r\n");
                break;
            }
        }

        // Periodic DRAM refresh and watchdog for long searches.
        if ((off & 0x3FF) == 0)
        {
            if (type != 'v' && gpio_get(38))
                cpuOps->refreshDRAM(cpu);
            watchdog_update();
        }
    }

    shPrintf("%d match%s found.\r\n", matches, matches == 1 ? "" : "es");

    if (autoHeld)
        cpu->hold = false;
}

// ---------------------------------------------------------------------------
// Command: cmp — compare physical memory with virtual PSRAM
//   cmp [f] <addr> <len>
//   Reads physical memory via readPhysicalMem (or fetchPhysicalMem with 'f')
//   and compares against virtual PSRAM at the same address (bank 0).
//   Outputs hex dump of physical data, highlighting bytes that differ from
//   virtual with '*' marker.  Shows diff count at end.
// ---------------------------------------------------------------------------
static void cmdCmp(t_CPU *cpu, int argc, char **argv)
{
    if (!cpu || !CPU_PSRAM(cpu)) { shPuts("CPU/PSRAM not initialised.\r\n"); return; }

    if (argc < 4)
    {
        shPuts("Usage: cmp [f] <physAddr> <virtAddr> <len>\r\n");
        shPuts("  physAddr = host address (16-bit)\r\n");
        shPuts("  virtAddr = PSRAM address (bits 23:16 = bank, 15:0 = offset)\r\n");
        shPuts("  f = use fetchPhysicalMem (M1 cycle) instead of readPhysicalMem\r\n");
        return;
    }

    int argIdx = 1;
    bool useFetch = false;
    if (argv[1][0] == 'f' && argv[1][1] == '\0')
    {
        useFetch = true;
        argIdx++;
    }

    if (argc - argIdx < 3)
    {
        shPuts("Usage: cmp [f] <physAddr> <virtAddr> <len>\r\n");
        return;
    }

    uint16_t physAddr = (uint16_t) parseAddr(argv[argIdx++]);
    uint32_t virtFullAddr = parseAddr(argv[argIdx++]);
    uint32_t len = parseAddr(argv[argIdx]);
    if (len == 0) len = 0x100;
    if (len > 0x10000) len = 0x10000;

    uint8_t  virtBank = (uint8_t)((virtFullAddr >> 16) & 0xFF);
    uint16_t virtAddr = (uint16_t)(virtFullAddr & 0xFFFF);
    uint32_t virtBase = (uint32_t) virtBank * MEMORY_PAGE_SIZE;

    // Auto-hold.
    bool autoHeld = false;
    if (!cpu->hold)
    {
        cpu->hold = true;
        int timeout = 3000;
        while (!cpu->holdAck && timeout > 0) { sleep_ms(1); timeout--; }
        if (cpu->holdAck)
            autoHeld = true;
        else
            cpu->hold = false;
    }

    uint32_t ramSize = MEMORY_PAGE_BANKS * MEMORY_PAGE_SIZE;
    int diffs = 0;

    shPrintf("\r\nCompare %s phys %04X vs PSRAM bank %d:%04X, %lu bytes:\r\n",
             useFetch ? "fetch" : "read", physAddr, virtBank, virtAddr, (unsigned long) len);

    for (uint32_t off = 0; off < len; off += 16)
    {
        uint16_t pLine = (uint16_t)(physAddr + off);
        uint16_t vLine = (uint16_t)(virtAddr + off);
        uint8_t phys[16], virt[16];
        int lineLen = ((len - off) < 16) ? (int)(len - off) : 16;

        for (int i = 0; i < lineLen; i++)
        {
            uint16_t pa = (uint16_t)(pLine + i);
            if (gpio_get(cpuOps->resetPin))
                phys[i] = useFetch ? cpuOps->fetchPhysicalMem(cpu, pa) : cpuOps->readPhysicalMem(cpu, pa);
            else
                phys[i] = 0xFF;

            // Read from flat 4MB PSRAM: bank * 64K + virtual offset.
            uint32_t vAddr = virtBase + (uint16_t)(vLine + i);
            virt[i] = CPU_PSRAM(cpu)->RAM[vAddr % ramSize];
        }

        // Print every line.  Physical hex (red on diff), virtual hex, ASCII of physical.
        shPrintf("%04X  ", pLine);

        // Physical hex — red bold on mismatch.
        for (int i = 0; i < lineLen; i++)
        {
            if (phys[i] != virt[i])
            {
                shPrintf("\033[1;31m%02X\033[0m ", phys[i]);
                diffs++;
            }
            else
            {
                shPrintf("%02X ", phys[i]);
            }
        }
        for (int i = lineLen; i < 16; i++)
            shPuts("   ");

        // Virtual hex — yellow bold on mismatch, '..' on match.
        shPuts(" ");
        for (int i = 0; i < lineLen; i++)
        {
            if (phys[i] != virt[i])
                shPrintf("\033[1;33m%02X\033[0m ", virt[i]);
            else
                shPuts(".. ");
        }
        for (int i = lineLen; i < 16; i++)
            shPuts("   ");

        // ASCII of physical data.
        shPuts(" |");
        for (int i = 0; i < lineLen; i++)
        {
            char c = (phys[i] >= 0x20 && phys[i] <= 0x7E) ? (char) phys[i] : '.';
            shWrite(&c, 1);
        }
        shPuts("|\r\n");

        // DRAM refresh when not using fetch (which already includes refresh).
        if (!useFetch && gpio_get(cpuOps->resetPin))
            cpuOps->refreshDRAM(cpu);

        if ((off & 0xFF) == 0)
        {
            shFlush();
            watchdog_update();
        }
    }

    shPrintf("%d difference(s) in %lu bytes.\r\n", diffs, (unsigned long) len);

    if (autoHeld)
        cpu->hold = false;
}

// ---------------------------------------------------------------------------
// Command: memmap — dump membankPtr[] (SRAM bank pointers)
//   memmap [block]     — dump all or one specific block
// ---------------------------------------------------------------------------
static void cmdMemmap(t_CPU *cpu, int argc, char **argv)
{
    if (!cpu)
    {
        shPuts("CPU not initialised.\r\n");
        return;
    }

    if (argc >= 2)
    {
        uint32_t block = parseAddr(argv[1]);
        if (block >= MEMORY_PAGE_BLOCKS)
        {
            shPrintf("Block out of range (0..%d).\r\n", MEMORY_PAGE_BLOCKS - 1);
            return;
        }
        uint32_t ptr = CPU_MEMBANKPTR(cpu)[block];
        uint8_t  memType = (ptr >> 24) & 0xFF;
        uint8_t  bank = (ptr >> 16) & 0xFF;
        uint16_t bankAddr = ptr & 0xFFFF;
        shPrintf("Block %03lX (CPU %04lX-%04lX): ptr=%08lX  type=%02X bank=%02X addr=%04X\r\n",
                 (unsigned long) block, (unsigned long)(block * MEMORY_BLOCK_SIZE),
                 (unsigned long)((block + 1) * MEMORY_BLOCK_SIZE - 1),
                 (unsigned long) ptr, memType, bank, bankAddr);
        shPrintf("  Types:");
        if (memType & MEMBANK_TYPE_PHYSICAL)      shPuts(" PHYSICAL");
        if (memType & MEMBANK_TYPE_PHYSICAL_VRAM) shPuts(" PHYS_VRAM");
        if (memType & MEMBANK_TYPE_PHYSICAL_HW)   shPuts(" PHYS_HW");
        if (memType & MEMBANK_TYPE_RAM)           shPuts(" RAM");
        if (memType & MEMBANK_TYPE_VRAM)          shPuts(" VRAM");
        if (memType & MEMBANK_TYPE_ROM)           shPuts(" ROM");
        if (memType & MEMBANK_TYPE_FUNC)          shPuts(" FUNC");
        if (memType & MEMBANK_TYPE_PTR)           shPuts(" PTR");
        if (memType == 0)                         shPuts(" UNKNOWN");
        shPuts("\r\n");
        return;
    }

    shPuts("\r\nSRAM membankPtr[] (128 x 512-byte blocks covering 64K):\r\n");
    shPuts("Block   CPU Range       Ptr        Type\r\n");
    for (uint32_t i = 0; i < MEMORY_PAGE_BLOCKS; i++)
    {
        uint32_t ptr = CPU_MEMBANKPTR(cpu)[i];
        uint8_t  memType = (ptr >> 24) & 0xFF;
        char typeStr[40] = "";
        if (memType & MEMBANK_TYPE_PHYSICAL)      strcat(typeStr, "PHY ");
        if (memType & MEMBANK_TYPE_PHYSICAL_VRAM) strcat(typeStr, "PVR ");
        if (memType & MEMBANK_TYPE_PHYSICAL_HW)   strcat(typeStr, "PHW ");
        if (memType & MEMBANK_TYPE_RAM)           strcat(typeStr, "RAM ");
        if (memType & MEMBANK_TYPE_VRAM)          strcat(typeStr, "VRM ");
        if (memType & MEMBANK_TYPE_ROM)           strcat(typeStr, "ROM ");
        if (memType & MEMBANK_TYPE_FUNC)          strcat(typeStr, "FNC ");
        if (memType & MEMBANK_TYPE_PTR)           strcat(typeStr, "PTR ");
        if (memType == 0)                         strcat(typeStr, "--- ");

        shPrintf(" %03lX    %04lX-%04lX    %08lX   %s\r\n",
                 (unsigned long) i,
                 (unsigned long)(i * MEMORY_BLOCK_SIZE),
                 (unsigned long)((i + 1) * MEMORY_BLOCK_SIZE - 1),
                 (unsigned long) ptr, typeStr);

        if ((i & 0x0F) == 0x0F)
            shFlush();
    }
}

// ---------------------------------------------------------------------------
// Command: memptr — dump PSRAM memPtr[] table
//   memptr <addr>      — show single entry
//   memptr              — summary (non-zero entries only)
// ---------------------------------------------------------------------------
static void cmdMemptr(t_CPU *cpu, int argc, char **argv)
{
    if (!cpu || !CPU_PSRAM(cpu))
    {
        shPuts("CPU/PSRAM not initialised.\r\n");
        return;
    }

    if (argc >= 2)
    {
        uint32_t addr = parseAddr(argv[1]);
        if (addr >= MEMORY_PAGE_SIZE)
        {
            shPrintf("Address out of range (0..%X).\r\n", MEMORY_PAGE_SIZE - 1);
            return;
        }
        uint32_t ptr = CPU_PSRAM(cpu)->memPtr[addr];
        shPrintf("memPtr[%04lX] = %08lX\r\n", (unsigned long) addr, (unsigned long) ptr);
        return;
    }

    // Summary: show non-zero entries.
    shPuts("\r\nPSRAM memPtr[] non-zero entries:\r\n");
    int count = 0;
    for (uint32_t i = 0; i < MEMORY_PAGE_SIZE; i++)
    {
        uint32_t ptr = CPU_PSRAM(cpu)->memPtr[i];
        if (ptr != 0)
        {
            shPrintf("  [%04lX] = %08lX\r\n", (unsigned long) i, (unsigned long) ptr);
            count++;
            if ((count & 0x1F) == 0)
                shFlush();
        }
    }
    if (count == 0)
        shPuts("  (all zero)\r\n");
    else
        shPrintf("  %d non-zero entries.\r\n", count);
}

// ---------------------------------------------------------------------------
// Command: iomap — show I/O port function mappings
//   iomap [port]       — show single port or summary of non-NULL entries
// ---------------------------------------------------------------------------
static void cmdIomap(t_CPU *cpu, int argc, char **argv)
{
    if (!cpu || !CPU_PSRAM(cpu))
    {
        shPuts("CPU/PSRAM not initialised.\r\n");
        return;
    }

    if (argc >= 2)
    {
        uint32_t port = parseAddr(argv[1]);
        if (port >= IO_PAGE_SIZE)
        {
            shPrintf("Port out of range (0..%X).\r\n", IO_PAGE_SIZE - 1);
            return;
        }
        uintptr_t fn = (uintptr_t) CPU_PSRAM(cpu)->ioPtr[port];
        shPrintf("ioPtr[%04lX] = %08lX%s\r\n", (unsigned long) port, (unsigned long) fn,
                 fn ? "" : " (physical)");
        return;
    }

    // Summary: show non-NULL entries (condensed — show ranges).
    shPuts("\r\nI/O ports with virtual handlers:\r\n");
    int count = 0;
    uint32_t rangeStart = 0;
    bool inRange = false;
    uintptr_t rangeFn = 0;

    for (uint32_t i = 0; i <= IO_PAGE_SIZE; i++)
    {
        uintptr_t fn = (i < IO_PAGE_SIZE) ? (uintptr_t) CPU_PSRAM(cpu)->ioPtr[i] : 0;
        if (fn != 0 && !inRange)
        {
            rangeStart = i;
            rangeFn = fn;
            inRange = true;
        }
        else if (inRange && (fn != rangeFn || i == IO_PAGE_SIZE))
        {
            if (i - 1 == rangeStart)
                shPrintf("  %04lX        -> %08lX\r\n", (unsigned long) rangeStart, (unsigned long) rangeFn);
            else
                shPrintf("  %04lX-%04lX   -> %08lX\r\n", (unsigned long) rangeStart, (unsigned long)(i - 1), (unsigned long) rangeFn);
            count++;
            if (fn != 0)
            {
                rangeStart = i;
                rangeFn = fn;
            }
            else
            {
                inRange = false;
            }
            if ((count & 0x1F) == 0)
                shFlush();
        }
    }
    if (count == 0)
        shPuts("  (all physical — no virtual handlers)\r\n");
    else
        shPrintf("  %d ranges.\r\n", count);
}

// ---------------------------------------------------------------------------
// Command: set — write a memmap, memptr or iomap entry
//   set memmap <block> <value>   — set _membankPtr[block] (0..127)
//   set memptr <addr> <value>    — set _z80PSRAM->memPtr[addr] (0..FFFF)
//   set iomap <port> <value>     — set _z80PSRAM->ioPtr[port] function pointer
//
// These directly modify the Z80 memory/IO mapping tables.  Use with care.
// The CPU should be held before modifying maps to avoid race conditions.
// ---------------------------------------------------------------------------
// Helper: try to parse a register name and set it. Returns true if matched.
// Reached through cpuOps->regSet — the Z80 implementation.
#ifdef TARGET_CPU_Z80
static bool z80RegSet(t_CPU *cpu, const char *name, const char *valStr)
{
    Z80 *z = &cpu->_Z80;

    // Flags special case: "set flags SZ-H-PNC" or "set flags ---P--"
    // Each position maps to a flag bit; uppercase letter = set, '-' = clear.
    if (strcasecmp(name, "flags") == 0)
    {
        const char *s = valStr;
        if (strlen(s) < 6 || strlen(s) > 8)
        {
            shPuts("Usage: set flags SZHPNC  (8 chars: S Z Y H X P N C, or - to clear)\r\n");
            return true;
        }
        // Pad to 8 chars if user omits Y/X (undocumented flags).
        char buf[9] = "--------";
        int slen = strlen(s);
        if (slen == 6)
        {
            // Short form: SZHPNC → map to S Z - H - P N C
            buf[0] = s[0]; buf[1] = s[1]; buf[3] = s[2];
            buf[5] = s[3]; buf[6] = s[4]; buf[7] = s[5];
        }
        else if (slen == 8)
        {
            memcpy(buf, s, 8);
        }
        else
        {
            shPuts("Flags: 8 chars (SZYH XPNC) or 6 chars (SZHPNC). Use - to clear.\r\n");
            return true;
        }
        uint8_t f = 0;
        if (buf[0] != '-') f |= Z80_SF;
        if (buf[1] != '-') f |= Z80_ZF;
        if (buf[2] != '-') f |= Z80_YF;
        if (buf[3] != '-') f |= Z80_HF;
        if (buf[4] != '-') f |= Z80_XF;
        if (buf[5] != '-') f |= Z80_PF;
        if (buf[6] != '-') f |= Z80_NF;
        if (buf[7] != '-') f |= Z80_CF;
        uint8_t old = z->af.uint8_values.at_0;
        z->af.uint8_values.at_0 = f;
        shPrintf("F = %02X (was %02X)  Flags: %c%c%c%c%c%c%c%c\r\n", f, old,
                 (f & Z80_SF) ? 'S' : '-', (f & Z80_ZF) ? 'Z' : '-',
                 (f & Z80_YF) ? 'Y' : '-', (f & Z80_HF) ? 'H' : '-',
                 (f & Z80_XF) ? 'X' : '-', (f & Z80_PF) ? 'P' : '-',
                 (f & Z80_NF) ? 'N' : '-', (f & Z80_CF) ? 'C' : '-');
        return true;
    }

    uint32_t val = parseAddr(valStr);

    // 16-bit register pairs.
    struct { const char *n; ZInt16 *r; } r16[] = {
        {"af",  &z->af},  {"bc",  &z->bc},  {"de",  &z->de},  {"hl",  &z->hl},
        {"af'", &z->af_}, {"bc'", &z->bc_}, {"de'", &z->de_}, {"hl'", &z->hl_},
        {"ix",  &z->ix_iy[0]}, {"iy",  &z->ix_iy[1]},
        {"sp",  &z->sp},  {"pc",  &z->pc},
    };
    for (int i = 0; i < (int)(sizeof(r16)/sizeof(r16[0])); i++)
    {
        if (strcasecmp(name, r16[i].n) == 0)
        {
            uint16_t old = r16[i].r->uint16_value;
            r16[i].r->uint16_value = (uint16_t) val;
            shPrintf("%s = %04X (was %04X)\r\n", r16[i].n, (uint16_t) val, old);
            return true;
        }
    }

    // 8-bit registers.
    struct { const char *n; zuint8 *r; } r8[] = {
        {"a",  &z->af.uint8_values.at_1}, {"f",   &z->af.uint8_values.at_0},
        {"b",  &z->bc.uint8_values.at_1}, {"c",   &z->bc.uint8_values.at_0},
        {"d",  &z->de.uint8_values.at_1}, {"e",   &z->de.uint8_values.at_0},
        {"h",  &z->hl.uint8_values.at_1}, {"l",   &z->hl.uint8_values.at_0},
        {"ixh", &z->ix_iy[0].uint8_values.at_1}, {"ixl", &z->ix_iy[0].uint8_values.at_0},
        {"iyh", &z->ix_iy[1].uint8_values.at_1}, {"iyl", &z->ix_iy[1].uint8_values.at_0},
        {"i",  &z->i}, {"r",  &z->r},
    };
    for (int i = 0; i < (int)(sizeof(r8)/sizeof(r8[0])); i++)
    {
        if (strcasecmp(name, r8[i].n) == 0)
        {
            uint8_t old = *r8[i].r;
            *r8[i].r = (uint8_t) val;
            shPrintf("%s = %02X (was %02X)\r\n", r8[i].n, (uint8_t) val, old);
            return true;
        }
    }

    // IM, IFF1, IFF2 (single-value fields).
    if (strcasecmp(name, "im") == 0)   { uint8_t old = z->im;   z->im   = (uint8_t) val; shPrintf("IM = %d (was %d)\r\n", val, old); return true; }
    if (strcasecmp(name, "iff1") == 0) { uint8_t old = z->iff1; z->iff1 = (uint8_t) val; shPrintf("IFF1 = %d (was %d)\r\n", val, old); return true; }
    if (strcasecmp(name, "iff2") == 0) { uint8_t old = z->iff2; z->iff2 = (uint8_t) val; shPrintf("IFF2 = %d (was %d)\r\n", val, old); return true; }

    return false;
}
#endif  // TARGET_CPU_Z80

static void cmdSet(t_CPU *cpu, int argc, char **argv)
{
    if (!cpu || !CPU_PSRAM(cpu)) { shPuts("CPU/PSRAM not initialised.\r\n"); return; }

    if (argc < 3)
    {
        shPuts("Usage: set <target> <value>\r\n");
        shPuts("  Registers (hold/step mode):\r\n");
        shPuts("    set af|bc|de|hl|sp|pc|ix|iy <hex>    — 16-bit register pair\r\n");
        shPuts("    set af'|bc'|de'|hl' <hex>            — alternate registers\r\n");
        shPuts("    set a|b|c|d|e|f|h|l|i|r <hex>        — 8-bit register\r\n");
        shPuts("    set ixh|ixl|iyh|iyl <hex>            — index half registers\r\n");
        shPuts("    set im|iff1|iff2 <value>             — interrupt mode/enables\r\n");
        shPuts("    set flags SZHPNC or SZ-H-PNC         — flag bits (- to clear)\r\n");
        shPuts("  Memory maps:\r\n");
        shPuts("    set memmap <block> <value>\r\n");
        shPuts("    set memptr <addr> <value>\r\n");
        shPuts("    set iomap  <port> <value>\r\n");
        return;
    }

    // Try register names first (needs only 2 args after 'set').
    if (argc >= 3 && cpuOps->regSet(cpu, argv[1], argv[2]))
        return;

    // Memory map targets need 3 args after 'set'.
    if (argc < 4)
    {
        shPrintf("Unknown register '%s'. Type 'set' for usage.\r\n", argv[1]);
        return;
    }

    const char *target = argv[1];
    uint32_t index = parseAddr(argv[2]);
    uint32_t value = parseAddr(argv[3]);

    // Lowercase the target name for matching.
    char tgt[8];
    for (int i = 0; i < 7 && target[i]; i++)
        tgt[i] = (char) tolower((unsigned char) target[i]);
    tgt[7] = '\0';

    if (strcmp(tgt, "memmap") == 0)
    {
        if (index >= MEMORY_PAGE_BLOCKS)
        {
            shPrintf("Block out of range (0..%X).\r\n", MEMORY_PAGE_BLOCKS - 1);
            return;
        }
        uint32_t old = CPU_MEMBANKPTR(cpu)[index];
        CPU_MEMBANKPTR(cpu)[index] = value;
        shPrintf("membankPtr[%03lX] = %08lX (was %08lX)\r\n",
                 (unsigned long) index, (unsigned long) value, (unsigned long) old);
    }
    else if (strcmp(tgt, "memptr") == 0)
    {
        if (index >= MEMORY_PAGE_SIZE)
        {
            shPrintf("Address out of range (0..%X).\r\n", MEMORY_PAGE_SIZE - 1);
            return;
        }
        uint32_t old = CPU_PSRAM(cpu)->memPtr[index];
        CPU_PSRAM(cpu)->memPtr[index] = value;
        shPrintf("memPtr[%04lX] = %08lX (was %08lX)\r\n",
                 (unsigned long) index, (unsigned long) value, (unsigned long) old);
    }
    else if (strcmp(tgt, "iomap") == 0)
    {
        if (index >= IO_PAGE_SIZE)
        {
            shPrintf("Port out of range (0..%X).\r\n", IO_PAGE_SIZE - 1);
            return;
        }
        uintptr_t old = (uintptr_t) CPU_PSRAM(cpu)->ioPtr[index];
        CPU_PSRAM(cpu)->ioPtr[index] = (t_MemoryFunc)(uintptr_t) value;
        shPrintf("ioPtr[%04lX] = %08lX (was %08lX)\r\n",
                 (unsigned long) index, (unsigned long) value, (unsigned long) old);
    }
    else
    {
        shPrintf("Unknown target '%s'. Use memmap, memptr or iomap.\r\n", target);
    }
}

// ---------------------------------------------------------------------------
// Command: status — system status overview
// ---------------------------------------------------------------------------
// Show the JSON the firmware actually BOOTS from.  That is the copy held in flash, written by a config
// apply - NOT /config.json on the SD card - and the two can differ, which is invisible from either end.
// "cfgjson" reports size and whether the sections are present; "cfgjson find <text>" shows the text in
// context; "cfgjson all" dumps the lot.
static void cmdCfgJson(t_CPU *cpu, int argc, char **argv)
{
    const t_FlashPartitionHeader *fp = (const t_FlashPartitionHeader *) (FLASH_START_PARTITION_TABLE_ADDR);
    int  app = fp->activeApp;
    const t_FlashAppConfigHeader *acfg = (const t_FlashAppConfigHeader *)
        (FLASH_APP_START_CONFIG_ADDR + (FLASH_APP_CONFIG_SIZE * (app - 1)));
    const char *json = acfg->s.configJSON;
    size_t len = 0;

    while (len < FLASH_APP_MAX_JSON_SIZE && json[len] != '\0')
        len++;

    (void) cpu;
    shPrintf("Stored config for app %d: %u bytes (max %u)\r\n", app, (unsigned) len,
             (unsigned) FLASH_APP_MAX_JSON_SIZE);
    if (len == 0 || len >= FLASH_APP_MAX_JSON_SIZE)
    {
        shPrintf("  empty or unterminated - a config apply has not stored a valid JSON here.\r\n");
        return;
    }

    if (argc >= 2 && strcasecmp(argv[1], "all") == 0)
    {
        // The stored JSON is minified - one enormous line - so wrap it for a terminal.  Break only at a
        // structural character, so a key or value is never split across lines and the output can still be
        // pasted back together.
        char line[96];
        int  col = 0;

        for (size_t i = 0; i < len; i++)
        {
            char ch = json[i];

            if (ch == '\r' || ch == '\n')
                continue;
            line[col++] = ch;

            bool boundary = (ch == ',' || ch == '{' || ch == '}' || ch == '[' || ch == ']');
            if ((boundary && col >= 60) || col >= (int) sizeof(line) - 1)
            {
                line[col] = '\0';
                shPrintf("%s\r\n", line);
                shFlush();
                col = 0;
            }
        }
        if (col > 0)
        {
            line[col] = '\0';
            shPrintf("%s\r\n", line);
        }
        shFlush();
        return;
    }

    if (argc >= 3 && strcasecmp(argv[1], "find") == 0)
    {
        const char *p = strstr(json, argv[2]);
        if (p == NULL)
        {
            shPrintf("  '%s' NOT present in the stored config.\r\n", argv[2]);
            return;
        }
        size_t at   = (size_t) (p - json);
        size_t from = (at > 120) ? at - 120 : 0;
        size_t show = ((len - from) > 200) ? 200 : (len - from);
        shPrintf("  '%s' found at offset %u:\r\n", argv[2], (unsigned) at);
        for (size_t i = 0; i < show; i += 72)
        {
            shPrintf("%.*s\r\n", (int) ((show - i) > 72 ? 72 : (show - i)), json + from + i);
            shFlush();
        }
        return;
    }

    // Default: the sections that matter, so a missing one is obvious at a glance.
    static const char *keys[] = { "\"device\"", "\"devices\"", "\"interlink\"", "\"drivers\"",
                                  "\"memory\"", "\"io\"" };
    for (unsigned k = 0; k < sizeof(keys) / sizeof(keys[0]); k++)
    {
        const char *p = strstr(json, keys[k]);
        shPrintf("  %-12s %s\r\n", keys[k], p ? "present" : "ABSENT");
    }
    shPrintf("  (cfgjson find <text> for context, cfgjson all to dump)\r\n");
}

static void cmdStatus(t_CPU *cpu, int argc, char **argv)
{
    (void) argc;
    (void) argv;

    // PSRAM size detected at boot by psram_init(); same global the Web GUI reports via ESP.c INF.
    extern size_t psramSize;

    shPuts("\r\n--- System Status ---\r\n");
    shPrintf("  CPU freq:    %lu Hz\r\n", (unsigned long) clock_get_hz(clk_sys));
    shPrintf("  PSRAM:       %s, %lu MB (%lu bytes)\r\n",
             (cpu && CPU_PSRAM(cpu)) ? "OK" : "not initialised",
             (unsigned long) (psramSize / (1024UL * 1024UL)), (unsigned long) psramSize);
    if (cpu)
    {
        shPrintf("  Host clock:  %lu Hz\r\n", (unsigned long) cpu->hostClkHz);
        shPrintf("  Emul speed:  %lu Hz\r\n", (unsigned long) cpu->emulSpeedHz);
        shPrintf("  Loop count:  %lu\r\n", (unsigned long) cpu->emulLoopCount);
        shPrintf("  HALT:        %d\r\n", cpu->halt);
        shPrintf("  Hold:        %d (ack=%d)\r\n", cpu->hold, cpu->holdAck);
        shPrintf("  Force reset: %d\r\n", cpu->forceReset);
#ifdef TARGET_CPU_Z80
        // /RFSH cycles are a Z80 feature; 6502 machines refresh DRAM from the video circuitry.
        shPrintf("  Refresh:     %s\r\n", cpu->refreshEnable ? "enabled" : "disabled");
#endif
    }
    else
    {
        shPrintf("  %s CPU:     not initialised\r\n", cpuOps->name);
    }
    shPrintf("  Uptime:      %lu ms\r\n", (unsigned long) to_ms_since_boot(get_absolute_time()));
}

// ---------------------------------------------------------------------------
// Command: ver — display firmware version and flash partition info
// Mirrors the original printVersionInfo() output from main.c.
// ---------------------------------------------------------------------------

// Compute a 32-bit additive checksum over flash contents (same as calcCheckSum in main.c).
static uint32_t shCalcCheckSum(uint32_t addr, uint32_t size)
{
    const uint8_t *flash = (const uint8_t *) HW_FLASHADDR_START;
    uint32_t chksum = 0;
    for (uint32_t idx = 0; idx < size; idx++)
        chksum += flash[addr + idx];
    return chksum;
}

static void cmdVer(t_CPU *cpu, int argc, char **argv)
{
    (void) cpu;
    (void) argc;
    (void) argv;

    const t_FlashPartitionHeader *fp = (const t_FlashPartitionHeader *) FLASH_START_PARTITION_TABLE_ADDR;
    const uint8_t *flash = (const uint8_t *) HW_FLASHADDR_START;

    shPrintf("\r\n  configured   = %s\r\n", fp->configured == FLASH_APP_CONFIGURED_FLAG ? "yes" : "no");
    shPrintf("  flash size   = %0lx\r\n", (unsigned long) PICO_FLASH_SIZE_BYTES);
    shPrintf("  cpu freq     = %dKHz\r\n", frequency_count_khz(CLOCKS_FC0_SRC_VALUE_CLK_SYS));
    shPrintf("  activeApp    = %d\r\n", fp->activeApp);
    shFlush();

    for (int idx = 0; idx < FLASH_APP_MAX_INSTANCES; idx++)
    {
        if (fp->config[idx].addr < 0x10000000 || fp->config[idx].addr > 0x10FFFFFF)
            continue;

        uint32_t flashOff = fp->config[idx].addr - HW_FLASHADDR_START;
        uint32_t maxSize = (idx == FLASH_APP_BOOTLOADER) ? FLASH_APP_BOOTLOADER_SIZE : FLASH_APP_SIZE;
        uint32_t chksum = shCalcCheckSum(flashOff, fp->config[idx].size);

        shPrintf("   Instance[%d]:\r\n", idx);
        shFlush();
        shPrintf("      addr        = %0lx\r\n", (unsigned long) fp->config[idx].addr);
        shPrintf("      size        = %0lx/%0lx\r\n", (unsigned long) fp->config[idx].size, (unsigned long) maxSize);
        shPrintf("      chksum      = %0lx/%0lx\r\n", (unsigned long) fp->config[idx].chksum, (unsigned long) chksum);
        shPrintf("      signature   = %02x%02x%02x%02x\r\n",
                 flash[flashOff + FLASH_APP_SIG_POS + 0], flash[flashOff + FLASH_APP_SIG_POS + 1],
                 flash[flashOff + FLASH_APP_SIG_POS + 2], flash[flashOff + FLASH_APP_SIG_POS + 3]);
        shFlush();

        // Application-specific fields (not bootloader).
        if (idx != FLASH_APP_BOOTLOADER)
        {
            if (fp->config[idx].size > 0)
            {
                const t_FlashAppConfigHeader *acfg = (const t_FlashAppConfigHeader *)
                    (FLASH_APP_START_CONFIG_ADDR + (FLASH_APP_CONFIG_SIZE * (idx - 1)));
                shPrintf("      cpu freq    = %dHz\r\n", acfg->s.cpufreq);
                shPrintf("      psram freq  = %dHz\r\n", acfg->s.psramfreq);
                shPrintf("      voltage     = %d\r\n", acfg->s.voltage);
                shPrintf("      stored roms = %d\r\n", acfg->s.romCount);
            }
            shPrintf("      cfgAddr     = %0lx\r\n", (unsigned long) fp->config[idx].cfgAddr);
            shPrintf("      cfgSize     = %0lx\r\n", (unsigned long) fp->config[idx].cfgSize);
            shFlush();
        }

        shPrintf("      license     = %s\r\n", fp->config[idx].license);
        shPrintf("      author      = %s\r\n", fp->config[idx].author);
        shPrintf("      description = %s\r\n", fp->config[idx].description);
        shPrintf("      version     = %s\r\n", fp->config[idx].version);
        shPrintf("      versionDate = %s\r\n", fp->config[idx].versionDate);
        shPrintf("      copyright   = %s\r\n", fp->config[idx].copyright);
        shFlush();
    }
}

// ---------------------------------------------------------------------------
// Command: drivers — list active drivers
// ---------------------------------------------------------------------------
static void cmdDrivers(t_CPU *cpu, int argc, char **argv)
{
    (void) argc;
    (void) argv;

    if (!cpu)
    {
        shPuts("CPU not initialised.\r\n");
        return;
    }

    shPrintf("\r\nActive drivers: %d\r\n", cpu->_drivers.drvCount);
    for (int d = 0; d < cpu->_drivers.drvCount; d++)
    {
        t_drvConfig *drv = &cpu->_drivers.driver[d];
        shPrintf("  [%d] %s (%s)\r\n", d, drv->name ? drv->name : "(null)",
                 drv->isPhysical ? "physical" : "virtual");
#ifdef TARGET_CPU_Z80
        shPrintf("       interfaces=%d  reset=%s  poll=%s  task=%s\r\n",
                 drv->ifCount,
                 drv->resetPtr ? "yes" : "no",
                 drv->pollPtr  ? "yes" : "no",
                 drv->taskPtr  ? "yes" : "no");
#else
        // The 6502 driver framework currently carries only the poll hook; reset and task handlers
        // have no counterpart yet.
        shPrintf("       interfaces=%d  poll=%s\r\n", drv->ifCount, drv->pollPtr ? "yes" : "no");
#endif
        for (int i = 0; i < drv->ifCount; i++)
        {
            t_drvIFConfig *ifc = &drv->ifConfig[i];
#ifdef TARGET_CPU_Z80
            shPrintf("       if[%d] \"%s\" phys=%d roms=%d addrMaps=%d ioMaps=%d\r\n",
                     i, ifc->name ? ifc->name : "(null)",
                     ifc->isPhysical, ifc->romCount, ifc->addrMapCount, ifc->ioMapCount);
#else
            // No ioMap on the 6502 — peripherals are memory mapped, so relocating an interface is
            // an address remap and addrMapCount covers it.
            shPrintf("       if[%d] \"%s\" phys=%d roms=%d addrMaps=%d\r\n",
                     i, ifc->name ? ifc->name : "(null)",
                     ifc->isPhysical, ifc->romCount, ifc->addrMapCount);
#endif
        }
    }

    // Show registered debug hooks.
    shPuts("\r\nDebug hooks:\r\n");
    shPrintf("  Machine: %s\r\n", cpu->dbgHooks.machineName ? cpu->dbgHooks.machineName : "(none)");
    shPrintf("  FDC:     %s %s\r\n",
             cpu->dbgHooks.fdcName ? cpu->dbgHooks.fdcName : "(none)",
             cpu->dbgHooks.fdcTraceDump ? "(trace available)" : "");
    shPrintf("  Trace:   %s %s\r\n",
             cpu->dbgHooks.machineTraceName ? cpu->dbgHooks.machineTraceName : "(none)",
             cpu->dbgHooks.machineTraceDump ? "(available)" : "");
    shPrintf("  Media:   %s %s\r\n",
             cpu->dbgHooks.qdName ? cpu->dbgHooks.qdName : "(none)",
             cpu->dbgHooks.qdTraceDump ? "(trace available)" : "");
}

// ---------------------------------------------------------------------------
// Command: hold / release — control Z80 CPU hold
// ---------------------------------------------------------------------------
static void cmdHold(t_CPU *cpu, int argc, char **argv)
{
    (void) argc;
    (void) argv;

    if (!cpu)
    {
        shPuts("CPU not initialised.\r\n");
        return;
    }

    cpu->hold = true;
    int timeout = 3000;
    while (!cpu->holdAck && timeout > 0)
    {
        sleep_ms(1);
        timeout--;
    }
    if (cpu->holdAck)
        shPuts("CPU held.\r\n");
    else
    {
        shPuts("Timeout waiting for hold ack.\r\n");
        cpu->hold = false;
    }
}

static void cmdRelease(t_CPU *cpu, int argc, char **argv)
{
    (void) argc;
    (void) argv;

    if (!cpu)
    {
        shPuts("CPU not initialised.\r\n");
        return;
    }

    cpu->hold = false;
    shPuts("CPU released.\r\n");
}

// ---------------------------------------------------------------------------
// Command: reset — force Z80 reset via Core 1's emulation loop
// Sets forceReset flag, briefly releases Core 1 to process it (which drives
// /RESET on the host bus, resets Z80 emulator, and calls driver handlers),
// then re-holds.  Clears trace/corruption logs for a clean capture.
//
// NOTE: This drives /RESET on the Z80 bus but does NOT press the host's
// IPL switch.  On machines like the MZ-2000 where the IPL switch sets a
// separate memory-mode latch, press the physical IPL switch instead,
// then use 'go' to hit the breakpoint at 0x0000.
// ---------------------------------------------------------------------------
static void cmdReset(t_CPU *cpu, int argc, char **argv)
{
    (void) argc;
    (void) argv;

    if (!cpu)
    {
        shPuts("CPU not initialised.\r\n");
        return;
    }

    // Clear trace and corruption logs for a clean capture from reset.
#ifdef INCLUDE_DBGSH
    cpu->dbgTraceHead = 0;
    cpu->dbgTraceCount = 0;
    cpu->dbgCorruptCount = 0;
    cpu->dbgCorruptHead = 0;
    cpu->dbgBpHit = false;
#endif

    // Hold the CPU first if it's running, so we have a clean state for the reset.
    // This prevents the hold-exit code from clearing forceReset before Core 1
    // reaches the reset check in the emulation loop.
    if (!cpu->hold || !cpu->holdAck)
    {
        cpu->hold = true;
        int timeout = 3000;
        while (!cpu->holdAck && timeout > 0) { sleep_ms(1); timeout--; }
        if (!cpu->holdAck)
        {
            shPuts("CPU hold timeout — cannot reset.\r\n");
            cpu->hold = false;
            return;
        }
    }

    // CPU is now held.  Set forceReset and release briefly so Core 1
    // can process the reset in the emulation loop (where it has proper PIO access).
    cpu->forceReset = true;
    __dmb();
    cpu->holdAck = false;
    __dmb();
    cpu->hold = false;

    // Give Core 1 time to process the reset (hardware reset takes ~250ms).
    shPrintf("Resetting %s + host hardware...\r\n", cpuOps->name);
    sleep_ms(500);
    watchdog_update();

    // Re-hold the CPU after reset.
    cpu->hold = true;
    int timeout = 3000;
    while (!cpu->holdAck && timeout > 0) { sleep_ms(1); timeout--; }
    if (!cpu->holdAck)
    {
        shPuts("Warning: CPU hold timeout after reset.\r\n");
        cpu->hold = false;
    }

    shPrintf("Reset complete. PC=%04X. Use 'step' or 'go'.\r\n", cpuOps->getPC(cpu));
    cmdRegs(cpu, 0, NULL);
}

// IPL reset — triggers BST mode via 8255 PPI Port C bit 3 (PC3) then resets the Z80.
// This replicates the hardware IPL RESET switch on MZ-80B / MZ-2000 / MZ-2500.
// The 8255 is at I/O 0xE0-0xE3; the control register at 0xE3 supports a bit set/reset
// command (bit 7 = 0): bits 3-1 = bit number, bit 0 = set(1) or reset(0).
//   Set PC3:   OUT 0xE3, 0x07  (bit_num=3, set)
//   Clear PC3: OUT 0xE3, 0x06  (bit_num=3, reset)
// BST is triggered on the falling edge of PC3 (1→0).
static void cmdIpl(t_CPU *cpu, int argc, char **argv)
{
    (void) argc;
    (void) argv;

    if (!cpu)
    {
        shPuts("CPU not initialised.\r\n");
        return;
    }

    // Clear trace and corruption logs for a clean capture from IPL.
#ifdef INCLUDE_DBGSH
    cpu->dbgTraceHead = 0;
    cpu->dbgTraceCount = 0;
    cpu->dbgCorruptCount = 0;
    cpu->dbgCorruptHead = 0;
    cpu->dbgBpHit = false;
#endif

    // Hold the CPU first if it's running.
    if (!cpu->hold || !cpu->holdAck)
    {
        cpu->hold = true;
        int timeout = 3000;
        while (!cpu->holdAck && timeout > 0) { sleep_ms(1); timeout--; }
        if (!cpu->holdAck)
        {
            shPuts("CPU hold timeout — cannot IPL reset.\r\n");
            cpu->hold = false;
            return;
        }
    }

    // Trigger BST via 8255 PPI Port C bit 3 (PC3).
    // First ensure PC3 is HIGH (set), then clear it to generate the falling edge.
    if (!cpuOps->writePhysicalIO)
    {
        shPrintf("'ipl' needs an I/O address space; the %s has none (peripherals are memory mapped).\r\n",
                 cpuOps->name);
        cpu->hold = false;
        return;
    }

    shPuts("Triggering IPL (BST via 8255 PC3)...\r\n");
    cpuOps->writePhysicalIO(cpu, 0xE3, 0x07);   // Set PC3 HIGH
    sleep_ms(1);
    cpuOps->writePhysicalIO(cpu, 0xE3, 0x06);   // Clear PC3 LOW → BST falling edge

    // Allow hardware to latch BST mode before triggering Z80 reset.
    sleep_ms(10);

    // Force Z80 reset and release Core 1 to process it.
    cpu->forceReset = true;
    __dmb();
    cpu->holdAck = false;
    __dmb();
    cpu->hold = false;

    // CPU is now running — let it boot normally.
    shPuts("IPL reset triggered.\r\n");
}

// Forward declarations for FDC debug functions in WD1773.c
static void cmdFdcTrace(t_CPU *cpu, int argc, char **argv)
{
    if (!cpu || !cpu->dbgHooks.fdcTraceDump)
    {
        shPuts("No FDC driver active.\r\n");
        return;
    }
    if (argc < 2)
    {
        bool on = cpu->dbgHooks.fdcTraceEnabled ? *cpu->dbgHooks.fdcTraceEnabled : false;
        shPrintf("%s trace is %s. Usage: fdctrace <on|off|dump>\r\n",
                 cpu->dbgHooks.fdcName ? cpu->dbgHooks.fdcName : "FDC", on ? "ON" : "OFF");
        return;
    }
    if (strcasecmp(argv[1], "dump") == 0)
        cpu->dbgHooks.fdcTraceDump();
    else if (cpu->dbgHooks.fdcTraceEnabled)
    {
        *cpu->dbgHooks.fdcTraceEnabled = (strcasecmp(argv[1], "on") == 0);
        shPrintf("%s trace %s\r\n",
                 cpu->dbgHooks.fdcName ? cpu->dbgHooks.fdcName : "FDC",
                 *cpu->dbgHooks.fdcTraceEnabled ? "ON" : "OFF");
    }
}

static void cmdMachineTrace(t_CPU *cpu, int argc, char **argv)
{
    (void) argc;
    (void) argv;
    if (!cpu || !cpu->dbgHooks.machineTraceDump)
    {
        shPuts("No machine trace driver active.\r\n");
        return;
    }
    cpu->dbgHooks.machineTraceDump();
}


// IFF1/IFF2/IM and the I vector register are Z80 interrupt machinery.
#ifdef TARGET_CPU_Z80
// Interrupt counter (in Z80CPU.c).
extern uint32_t intAckCount;

static void cmdIntCount(t_CPU *cpu, int argc, char **argv)
{
    (void) argc; (void) argv;
    // Also read /INT pin right now.
    int intPinNow = (((sio_hw_t *) 0xd0000000)->gpio_hi_in & 2) == 0 ? 1 : 0;
    shPrintf("Interrupt ACKs: %lu  IFF1=%d IFF2=%d IM=%d I=%02X  /INT=%s  pinLow=%lu\r\n",
             (unsigned long)intAckCount,
             cpu ? (int)cpu->_Z80.iff1 : -1,
             cpu ? (int)cpu->_Z80.iff2 : -1,
             cpu ? (int)cpu->_Z80.im : -1,
             cpu ? (int)cpu->_Z80.i : -1,
             intPinNow ? "ACTIVE" : "high",
             cpu ? (unsigned long)cpu->intPinLowCount : 0);
}
#endif  // TARGET_CPU_Z80

// The virtual peripherals the shell can inspect (CTC/PIO/SIO, 8253/8255, ACIA/USART, MSM5832 RTC,
// Centronics, Latch...). The framework is shared by both CPUs; only the Z80 DMA command is Z80-bus only.
#include "dbgsh_devices.inl"

// One-shot physical→PSRAM sync: copy entire 64K from physical bus to PSRAM bank 0.
// Usage: psync [start end]  — default 0000-FFFF. Runs while Z80 is held (no AHB contention).
// Includes periodic DRAM refresh and /RESET check (same pattern as cmdDm).
static void cmdPsync(t_CPU *cpu, int argc, char **argv)
{
    uint32_t start = 0x0000;
    uint32_t end   = 0xFFFF;
    if (argc >= 3)
    {
        start = strtoul(argv[1], NULL, 16);
        end   = strtoul(argv[2], NULL, 16);
    }
    if (end > 0xFFFF) end = 0xFFFF;
    if (start > end) { shPrintf("Invalid range\r\n"); return; }

    // If /RESET is LOW, physical bus cycles would hang (host clock may be gated).
    if (!gpio_get(38))
    {
        shPrintf("ERROR: /RESET is LOW — physical bus unavailable\r\n");
        return;
    }

    shPrintf("Syncing physical bus -> PSRAM bank 0 (%04lX-%04lX)...\r\n",
             (unsigned long)start, (unsigned long)end);
    uint32_t mismatch = 0;
    for (uint32_t a = start; a <= end; a++)
    {
        uint8_t physByte = gpio_get(38) ? cpuOps->readPhysicalMem(cpu, (uint16_t)a) : 0xFF;
        uint8_t psramByte = CPU_PSRAM(cpu)->RAM[a];
        if (physByte != psramByte)
            mismatch++;
        CPU_PSRAM(cpu)->RAM[a] = physByte;

        // DRAM refresh every 16 bytes to prevent DRAM decay.
        if ((a & 0x0F) == 0x0F && gpio_get(38))
            cpuOps->refreshDRAM(cpu);
    }
    shPrintf("Done. %lu bytes synced, %lu mismatches\r\n",
             (unsigned long)(end - start + 1), (unsigned long)mismatch);
}

static bool ensureHeld(t_CPU *cpu);   // Defined with the in/out commands below.

// SIO-paced physical I/O for qdprobe: the Z80 SIO needs several Z80-clock cycles of recovery time
// between chip accesses. The emulated Z80's instruction pacing provides that naturally; back-to-back
// firmware-speed accesses get swallowed. ~10us spacing ~ a 3.5MHz Z80's OUT/IN cadence.
static void qdSioWr(t_CPU *cpu, uint16_t port, uint8_t val)
{
    cpuOps->writePhysicalIO(cpu, port, val);
    busy_wait_us(10);
}
static uint8_t qdSioRd(t_CPU *cpu, uint16_t port)
{
    uint8_t v = cpuOps->readPhysicalIO(cpu, port);
    busy_wait_us(10);
    return v;
}

// ---------------------------------------------------------------------------
// Command: qdprobe — hand-drive the REAL QD SIO (ports F4/F6/F7) and map its
// signals against the mechanical head cycle.
//   qdprobe [seconds]     (default 20, max 60)
// Holds the CPU, brings the SIO to the MZ-1E14 baseline (interrupts off, sync
// mode, sync chars 16H), starts the motor with hunt armed, then samples both
// channels' RR0 every ~5ms logging timestamped TRANSITIONS. Whenever sync
// latches (ChA RR0 bit4 -> 0) the first 8 block bytes are read and logged and
// the hunt re-armed - so every sync window across the pass is visible. Motor
// off at the end; the CPU stays held (use 'go' to resume).
// ---------------------------------------------------------------------------
// qdprobe engine-mode pacing (us between SIO accesses), settable per run.
static int qdPaceUs = 10;
static void qdEWr(t_CPU *cpu, uint16_t port, uint8_t val)
{
    cpuOps->writePhysicalIO(cpu, port, val);
    busy_wait_us((uint32_t) qdPaceUs);
}
static uint8_t qdERd(t_CPU *cpu, uint16_t port)
{
    uint8_t v = cpuOps->readPhysicalIO(cpu, port);
    busy_wait_us((uint32_t) qdPaceUs);
    return v;
}
static uint8_t qdEStat(t_CPU *cpu, uint16_t port)   // WR0=10 (reset ext/status) then read RR0.
{
    qdEWr(cpu, port, 0x10);
    return qdERd(cpu, port);
}

// ---------------------------------------------------------------------------
// qdprobe eng [pace_us] — replay the TZFS QD ENGINE's exact sequence (init,
// alignment, first hunt without re-init, FNBLK read, then per-block full
// re-init + hunt + block-head read) at the given SIO access pacing, logging
// each phase. Reproduces/exonerates the E:xx32 wedge under firmware control.
// ---------------------------------------------------------------------------
static void qdProbeEngine(t_CPU *cpu, int paceUs)
{
    const uint16_t A_C = 0xF6, B_C = 0xF7, A_D = 0xF4;
    static const uint8_t initTbl[] = {0x58, 0x04, 0x10, 0x05, 0x04, 0x03, 0xD0, 0x06, 0x16, 0x07, 0x16};
    qdPaceUs = paceUs;
    uint64_t t0 = time_us_64();
#define EMS() (uint32_t)((time_us_64() - t0) / 1000)

    shPrintf("QDPROBE-ENG: pace=%dus\r\n", paceUs);
    // Baseline + init + motor, exactly as the engine does.
    qdEWr(cpu, B_C, 0x01); qdEWr(cpu, B_C, 0x00);
    qdEWr(cpu, A_C, 0x01); qdEWr(cpu, A_C, 0x00);
    for (unsigned i = 0; i < sizeof(initTbl); i++) qdEWr(cpu, A_C, initTbl[i]);
    qdEWr(cpu, B_C, 0x05); qdEWr(cpu, B_C, 0x80);

    // ChA DCD wait.
    uint64_t ph = time_us_64();
    while (!(qdEStat(cpu, A_C) & 0x08) && (time_us_64() - ph) < 3000000) { watchdog_update(); }
    shPrintf("t=%5lums ChA-DCD ok (A=%02X)\r\n", (unsigned long) EMS(), qdEStat(cpu, A_C));

    // Alignment: ChB low then high.
    ph = time_us_64();
    while ((qdEStat(cpu, B_C) & 0x08) && (time_us_64() - ph) < 10000000) { watchdog_update(); sleep_ms(2); }
    shPrintf("t=%5lums HOME low\r\n", (unsigned long) EMS());
    ph = time_us_64();
    while (!(qdEStat(cpu, B_C) & 0x08) && (time_us_64() - ph) < 10000000) { watchdog_update(); sleep_ms(2); }
    shPrintf("t=%5lums HOME high (pass start)\r\n", (unsigned long) EMS());
    busy_wait_us(160000);   // 160ms + 110ms settle, as the engine.
    busy_wait_us(110000);

    for (int blk = 0; blk < 4; blk++)
    {
        if (blk > 0)
        {
            // FINDBLK-style FULL re-init between blocks - the suspect sequence.
            qdEWr(cpu, A_C, 0x58);
            qdEWr(cpu, B_C, 0x05); qdEWr(cpu, B_C, 0x80);
            for (unsigned i = 0; i < sizeof(initTbl); i++) qdEWr(cpu, A_C, initTbl[i]);
            busy_wait_us(2000);   // the engine's short (BC=3 ~2ms) settle.
        }
        // Arm hunt.
        qdEWr(cpu, B_C, 0x05); qdEWr(cpu, B_C, 0x82);
        qdEWr(cpu, A_C, 0x03); qdEWr(cpu, A_C, 0xD3);
        // Sync poll (up to 3s), sampling like the engine's tight loop.
        ph = time_us_64();
        uint8_t a = 0xFF;
        bool found = false;
        while ((time_us_64() - ph) < 3000000)
        {
            a = qdEStat(cpu, A_C);
            if (!(a & 0x10)) { found = true; break; }
            watchdog_update();
        }
        if (!found)
        {
            shPrintf("t=%5lums blk%d SYNC TIMEOUT A=%02X B=%02X\r\n", (unsigned long) EMS(), blk, a, qdEStat(cpu, B_C));
            continue;
        }
        shPrintf("t=%5lums blk%d sync (A=%02X)\r\n", (unsigned long) EMS(), blk, a);
        // Hunt off, wait Rx, address-mark mode, read the block head - engine-style, with the
        // engine's per-byte status checks so a DCD anomaly is caught and reported identically.
        qdEWr(cpu, A_C, 0x03); qdEWr(cpu, A_C, 0xC3);
        ph = time_us_64();
        while (!(qdEStat(cpu, A_C) & 0x01) && (time_us_64() - ph) < 10000) { }
        qdEWr(cpu, A_C, 0x03); qdEWr(cpu, A_C, 0xC9);
        uint8_t bytes[8];
        int n = 0;
        ph = time_us_64();
        while (n < 8 && (time_us_64() - ph) < 300000)
        {
            uint8_t st = qdEStat(cpu, A_C);
            if (!(st & 0x08))
            {
                shPrintf("t=%5lums blk%d BYTE#%d DCD-FAIL st=%02X (the E:xx32 condition!)\r\n",
                         (unsigned long) EMS(), blk, n, st);
                break;
            }
            if (st & 0x01)
            {
                bytes[n++] = qdERd(cpu, A_D);
                ph = time_us_64();
            }
            watchdog_update();
        }
        shPrintf("t=%5lums blk%d %d bytes:", (unsigned long) EMS(), blk, n);
        for (int i = 0; i < n; i++) shPrintf(" %02X", bytes[i]);
        shPuts("\r\n");
    }

    qdEWr(cpu, A_C, 0x05); qdEWr(cpu, A_C, 0x60);
    qdEWr(cpu, B_C, 0x05); qdEWr(cpu, B_C, 0x00);
    shPuts("QDPROBE-ENG: done, motor off.\r\n");
#undef EMS
}

static void cmdQdProbe(t_CPU *cpu, int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "eng") == 0)
    {
        if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }
        if (!ensureHeld(cpu)) return;
        int pace = (argc > 2) ? atoi(argv[2]) : 3;
        if (pace < 1)  pace = 1;
        if (pace > 50) pace = 50;
        qdProbeEngine(cpu, pace);
        return;
    }

    if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }
    if (!ensureHeld(cpu)) return;

    int secs = (argc > 1) ? atoi(argv[1]) : 20;
    if (secs < 2)  secs = 2;
    if (secs > 60) secs = 60;

    const uint16_t A_C = 0xF6, B_C = 0xF7, A_D = 0xF4;
    static const uint8_t initTbl[] = {0x58, 0x04, 0x10, 0x05, 0x04, 0x03, 0xD0, 0x06, 0x16, 0x07, 0x16};

    // SIO baseline: interrupts off on both channels, then the MZ-1E14 ROM's init table to ChA.
    qdSioWr(cpu, B_C, 0x01); qdSioWr(cpu, B_C, 0x00);
    qdSioWr(cpu, A_C, 0x01); qdSioWr(cpu, A_C, 0x00);
    for (unsigned i = 0; i < sizeof(initTbl); i++)
    {
        qdSioWr(cpu, A_C, initTbl[i]);
        if (initTbl[i] == 0x58)
            busy_wait_us(50);       // Extra settle after the channel reset.
    }

    // Motor on (ChB WR5 = 80H), then hunt armed (ChB WR5 = 82H, ChA WR3 = D3H).
    qdSioWr(cpu, B_C, 0x05); qdSioWr(cpu, B_C, 0x80);
    qdSioWr(cpu, B_C, 0x05); qdSioWr(cpu, B_C, 0x82);
    qdSioWr(cpu, A_C, 0x03); qdSioWr(cpu, A_C, 0xD3);
    shPrintf("QDPROBE: motor on, hunting, %ds (A=ChA RR0: b3=HDST b4=hunt b0=Rx; B=ChB RR0: b3=HOME)\r\n", secs);

    uint64_t t0 = time_us_64();
    uint8_t  lastA = 0xFF, lastB = 0xFF;
    int      syncCount = 0;
    while ((time_us_64() - t0) < (uint64_t) secs * 1000000ULL)
    {
        qdSioWr(cpu, A_C, 0x10);
        uint8_t a = qdSioRd(cpu, A_C);
        qdSioWr(cpu, B_C, 0x10);
        uint8_t b = qdSioRd(cpu, B_C);
        uint32_t ms = (uint32_t)((time_us_64() - t0) / 1000);

        if (a != lastA || b != lastB)
        {
            shPrintf("t=%5lums A=%02X B=%02X%s%s%s\r\n", (unsigned long) ms, a, b,
                     (a & 0x08) ? " HDST" : "", (b & 0x08) ? " HOME" : "",
                     (a & 0x10) ? "" : " SYNC!");
            lastA = a; lastB = b;
        }

        if (!(a & 0x10))   // Sync latched: hunt off, grab the first block bytes, then re-arm.
        {
            syncCount++;
            qdSioWr(cpu, A_C, 0x03); qdSioWr(cpu, A_C, 0xC3);
            uint8_t bytes[8];
            int n = 0;
            uint64_t bt = time_us_64();
            while (n < 8 && (time_us_64() - bt) < 200000)
            {
                qdSioWr(cpu, A_C, 0x10);
                if (qdSioRd(cpu, A_C) & 0x01)
                {
                    bytes[n++] = qdSioRd(cpu, A_D);
                    bt = time_us_64();
                }
            }
            shPrintf("t=%5lums SYNC #%d, %d bytes:", (unsigned long) ms, syncCount, n);
            for (int i = 0; i < n; i++)
                shPrintf(" %02X", bytes[i]);
            shPuts("\r\n");
            qdSioWr(cpu, A_C, 0x03); qdSioWr(cpu, A_C, 0xD3);  // re-arm hunt.
            lastA = 0xFF;
        }
        watchdog_update();
        sleep_ms(5);
    }

    // Motor off (ChA WR5 = 60H releases RTS/WRGA, ChB WR5 = 00H drops DTR/MTON).
    qdSioWr(cpu, A_C, 0x05); qdSioWr(cpu, A_C, 0x60);
    qdSioWr(cpu, B_C, 0x05); qdSioWr(cpu, B_C, 0x00);
    shPrintf("QDPROBE: done, %d sync events, motor off. CPU held - 'go' to resume.\r\n", syncCount);
}

static void cmdQdTrace(t_CPU *cpu, int argc, char **argv)
{
    if (!cpu || !cpu->dbgHooks.qdTraceDump)
    {
        shPuts("No QD/media driver active.\r\n");
        return;
    }
    if (argc < 2)
    {
        bool on = cpu->dbgHooks.qdTraceEnabled ? *cpu->dbgHooks.qdTraceEnabled : false;
        shPrintf("%s trace is %s. Usage: qdtrace <on|off|dump>\r\n",
                 cpu->dbgHooks.qdName ? cpu->dbgHooks.qdName : "QD", on ? "ON" : "OFF");
        return;
    }
    if (strcasecmp(argv[1], "dump") == 0)
        cpu->dbgHooks.qdTraceDump();
    else if (cpu->dbgHooks.qdTraceEnabled)
    {
        *cpu->dbgHooks.qdTraceEnabled = (strcasecmp(argv[1], "on") == 0);
        shPrintf("%s trace %s\r\n",
                 cpu->dbgHooks.qdName ? cpu->dbgHooks.qdName : "QD",
                 *cpu->dbgHooks.qdTraceEnabled ? "ON" : "OFF");
    }
}

// ---------------------------------------------------------------------------
// Command: dskimage — read/write physical floppy ↔ DSK file on SD card
// ---------------------------------------------------------------------------

// Named disk formats, so the common cases don't need four remembered numbers. Anything not listed can
// still be given as explicit "cyls heads spt secsize". Density is what the FDC is told to use; only a
// controller with a software density select (the Sharp X1's MB8877A) acts on it.
typedef struct
{
    const char *name;
    int         cyls, heads, spt, secSize, density;
    const char *note;
} t_DbgShDskFormat;

static const t_DbgShDskFormat dbgShDskFormats[] = {
    {"2d",     40, 2, 16, 256,  DBGSH_DENSITY_MFM, "320KB  - Sharp X1 / MZ standard 5.25\""},
    {"2dd",    80, 2, 16, 256,  DBGSH_DENSITY_MFM, "640KB  - double track density"},
    {"2hd",    77, 2,  8, 1024, DBGSH_DENSITY_MFM, "1.23MB - Japanese 2HD, 8x1024"},
    {"2hd26",  77, 2, 26, 256,  DBGSH_DENSITY_MFM, "1.02MB - 2HD variant, 26x256"},
    {"2s",     35, 2, 16, 256,  DBGSH_DENSITY_MFM, "280KB  - 35-cylinder single-density-era layout"},
    {"1d",     40, 1, 16, 256,  DBGSH_DENSITY_MFM, "160KB  - single sided"},
    {"2d-fm",  40, 2, 16, 128,  DBGSH_DENSITY_FM,  "160KB  - FM (single density)"},
};
static const int dbgShDskFormatCount = (int) (sizeof(dbgShDskFormats) / sizeof(dbgShDskFormats[0]));

static const t_DbgShDskFormat *dbgShFindDskFormat(const char *name)
{
    for (int i = 0; i < dbgShDskFormatCount; i++)
        if (strcasecmp(name, dbgShDskFormats[i].name) == 0)
            return &dbgShDskFormats[i];
    return NULL;
}

static void dbgShListDskFormats(void)
{
    shPuts("Disk formats:\r\n");
    for (int i = 0; i < dbgShDskFormatCount; i++)
    {
        const t_DbgShDskFormat *f = &dbgShDskFormats[i];
        shPrintf("  %-7s %2d cyl x %d head x %2d sec x %4d B  %-3s  %s\r\n", f->name, f->cyls, f->heads,
                 f->spt, f->secSize, f->density == DBGSH_DENSITY_FM ? "FM" : "MFM", f->note);
    }
}

static void cmdDskImage(t_CPU *cpu, int argc, char **argv)
{
    if (argc >= 2 && strcasecmp(argv[1], "formats") == 0)
    {
        dbgShListDskFormats();
        return;
    }
    if (argc >= 2 && strcasecmp(argv[1], "probe") == 0)
    {
        if (!cpu || !cpu->dbgHooks.diskProbeStart)
        {
            shPuts("Disk probe not supported by this driver.\r\n");
            return;
        }
        int drive = (argc >= 3) ? atoi(argv[2]) : 0;
        if (cpu->dbgHooks.diskProbeStart(drive))
            shPrintf("Disk probe armed: drive %d (read-only, writes nothing)\r\n", drive);
        else
            shPuts("Failed to arm disk probe\r\n");
        return;
    }
    if (!cpu || (!cpu->dbgHooks.diskImagingStart && !cpu->dbgHooks.diskWriteStart))
    {
        shPuts("No disk imaging driver active.\r\n");
        return;
    }
    if (argc < 2)
    {
        shPuts("Usage: dskimage read  <filename> [drive] [format | cyls heads spt secsize] [fm|mfm]\r\n"
               "       dskimage write <filename> [drive] [format | cyls heads spt secsize] [fm|mfm]\r\n"
               "       dskimage <filename> [...]   (same as read)\r\n"
               "       dskimage probe [drive]      (read-only: what sector IDs are on the disk?)\r\n"
               "       dskimage formats            (list the named formats)\r\n"
               "  read:  physical floppy → DSK/D88 file on SD card\r\n"
               "  write: DSK/D88 file on SD card → physical floppy\r\n"
               "  drive  = physical drive 0-3 (default 0)\r\n"
               "  format = a name from 'dskimage formats' (e.g. 2d, 2dd, 2hd), or four numbers\r\n"
               "  omitted/0 geometry = the driver's default for the machine. A D88/DSK write takes its\r\n"
               "  geometry from the file; a FLAT image (.2d/.img) needs it here if it isn't a known size.\r\n"
               "  fm|mfm = force the recording density on controllers that can switch it (Sharp X1)\r\n"
               "  The read filename's extension picks the output format: .d88 = D88, else a flat dump.\r\n"
               "  e.g. dskimage read x1/game.d88 0 2d      dskimage read hd.d88 0 2hd\r\n"
               "       dskimage write x1/game.d88 0        dskimage write x1/game.2d 0 2d\r\n");
        return;
    }

    // Determine direction: explicit "read"/"write" or default to read.
    bool isWrite = false;
    int fileArg = 1;
    if (strcasecmp(argv[1], "write") == 0)
    {
        isWrite = true;
        fileArg = 2;
    }
    else if (strcasecmp(argv[1], "read") == 0)
    {
        fileArg = 2;
    }

    if (fileArg >= argc)
    {
        shPuts("Error: filename required.\r\n");
        return;
    }

    // Scan the trailing arguments for a density override; it may appear anywhere after the filename so
    // "write <file> 0 fm" and "read <file> 0 2hd fm" both work. Removing it from the positional count
    // keeps the numeric geometry form unambiguous.
    int density = DBGSH_DENSITY_AUTO;
    int nArg = argc;
    for (int i = fileArg + 1; i < argc; i++)
    {
        if (strcasecmp(argv[i], "fm") == 0 || strcasecmp(argv[i], "mfm") == 0)
        {
            density = (strcasecmp(argv[i], "fm") == 0) ? DBGSH_DENSITY_FM : DBGSH_DENSITY_MFM;
            if (i < nArg) nArg = i;   // Positional args end here.
        }
    }

    // The drive sits between the filename and the geometry. Allow it to be left out when a format name
    // follows the filename directly ("dskimage read x.d88 2d"), which would otherwise atoi() to drive 2.
    int drive = 0;
    int geoArg = fileArg + 2;                        // First geometry token.
    if (fileArg + 1 < nArg)
    {
        if (dbgShFindDskFormat(argv[fileArg + 1]) != NULL)
            geoArg = fileArg + 1;                    // No drive given - the format starts here.
        else
            drive = atoi(argv[fileArg + 1]);
    }

    // Geometry: either a single format name or the four explicit numbers (0/omitted = driver default). Both
    // directions accept it — a write needs it too when the image is a flat sector dump with no header to
    // describe itself (the common X1 .2d form); a D88/DSK write ignores it and uses the file's own header.
    // NB: every format name starts with a digit ("2d", "2hd", ...), so the name lookup has to come FIRST -
    // a leading-digit test would send "2d" down the numeric path and atoi() it to a 2-cylinder disk.
    int cylinders = 0, heads = 0, spt = 0, secSize = 0;
    const t_DbgShDskFormat *fmt = (geoArg < nArg) ? dbgShFindDskFormat(argv[geoArg]) : NULL;
    if (fmt != NULL)
    {
        cylinders = fmt->cyls; heads = fmt->heads; spt = fmt->spt; secSize = fmt->secSize;
        if (density == DBGSH_DENSITY_AUTO)
            density = fmt->density;   // An explicit fm/mfm on the line still wins.
    }
    else if (geoArg < nArg && !isdigit((unsigned char) argv[geoArg][0]))
    {
        shPrintf("Unknown format '%s' — try 'dskimage formats'.\r\n", argv[geoArg]);
        return;
    }
    else
    {
        cylinders = (geoArg + 0 < nArg) ? atoi(argv[geoArg + 0]) : 0;
        heads     = (geoArg + 1 < nArg) ? atoi(argv[geoArg + 1]) : 0;
        spt       = (geoArg + 2 < nArg) ? atoi(argv[geoArg + 2]) : 0;
        secSize   = (geoArg + 3 < nArg) ? atoi(argv[geoArg + 3]) : 0;
    }

    if (isWrite)
    {
        if (!cpu->dbgHooks.diskWriteStart)
        {
            shPuts("Disk write not supported by this driver.\r\n");
            return;
        }
        if (cpu->dbgHooks.diskWriteStart(argv[fileArg], drive, cylinders, heads, spt, secSize, density))
            shPrintf("Disk write armed: %s → floppy drive %d\r\n", argv[fileArg], drive);
        else
            shPrintf("Failed to arm disk write\r\n");
        return;
    }

    if (!cpu->dbgHooks.diskImagingStart)
    {
        shPuts("Disk read not supported by this driver.\r\n");
        return;
    }
    if (cpu->dbgHooks.diskImagingStart(argv[fileArg], drive, cylinders, heads, spt, secSize, density))
        shPrintf("Disk imaging armed: floppy drive %d → %s\r\n", drive, argv[fileArg]);
    else
        shPrintf("Failed to arm disk imaging\r\n");
}

// ---------------------------------------------------------------------------
// Command: echo — toggle character echo
// ---------------------------------------------------------------------------
static void cmdEcho(t_CPU *cpu, int argc, char **argv)
{
    (void) cpu;

    if (argc >= 2)
    {
        if (strcmp(argv[1], "on") == 0)
            shell.echoEnabled = true;
        else if (strcmp(argv[1], "off") == 0)
            shell.echoEnabled = false;
        else
        {
            shPuts("Usage: echo [on|off]\r\n");
            return;
        }
    }
    else
    {
        shell.echoEnabled = !shell.echoEnabled;
    }
    shPrintf("Echo %s.\r\n", shell.echoEnabled ? "on" : "off");
}

// ---------------------------------------------------------------------------
// Command: hist — display command history
//   hist [n]    — show last n entries (default: all)
// ---------------------------------------------------------------------------
static void cmdHist(t_CPU *cpu, int argc, char **argv)
{
    (void) cpu;

    if (shell.histCount == 0)
    {
        shPuts("History empty.\r\n");
        return;
    }

    int n = (argc >= 2) ? (int) strtoul(argv[1], NULL, 0) : shell.histCount;
    if (n <= 0 || n > shell.histCount)
        n = shell.histCount;

    shPrintf("\r\nHistory (last %d of %d):\r\n", n, shell.histCount);
    int start = (shell.histHead - n + DBGSH_HIST_SIZE) % DBGSH_HIST_SIZE;
    for (int i = 0; i < n; i++)
    {
        int slot = (start + i) % DBGSH_HIST_SIZE;
        shPrintf("  %3d  %s\r\n", i + 1, shell.history[slot]);
    }
}

// ---------------------------------------------------------------------------
// Command: save — force-save command history to ESP32 SD card now
//   save             — save to default file (dbghist.txt)
// History is also auto-saved every 5 seconds when changed.
// ---------------------------------------------------------------------------
static void cmdSaveHist(t_CPU *cpu, int argc, char **argv)
{
    (void) cpu;
    (void) argc;
    (void) argv;

    if (shell.histCount == 0)
    {
        shPuts("History empty.\r\n");
        return;
    }

    histSave();
    shPrintf("Saved %d entries to %s.\r\n", shell.histCount, DBGSH_HIST_FILE);
}

// ---------------------------------------------------------------------------
// Command: load — load a file from SD card into memory
//   load <p|v> <filename> <addr> [len] [fileofs]
//   p = physical bus write, v = virtual PSRAM (bank 0)
//   filename is relative to /sdcard/ on the ESP32
//   len is optional — if omitted, loads the entire file (up to 64KB)
// ---------------------------------------------------------------------------
static void cmdLoad(t_CPU *cpu, int argc, char **argv)
{
    if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }

    if (argc < 4)
    {
        shPuts("Usage: load <p|v> <filename> <addr> [len] [fileofs]\r\n"
               "  p = physical bus write, v = virtual PSRAM bank 0\r\n"
               "  filename relative to /sdcard/ on ESP32\r\n"
               "  len optional — omit to load entire file (max 64KB)\r\n");
        return;
    }

    bool physical = (argv[1][0] == 'p' || argv[1][0] == 'P');
    const char *fileName = argv[2];
    uint32_t addr = (uint32_t) strtoul(argv[3], NULL, 0);
    uint32_t len = (argc >= 5) ? (uint32_t) strtoul(argv[4], NULL, 0) : 0x10000;
    int fileOfs = (argc >= 6) ? (int) strtoul(argv[5], NULL, 0) : 0;

    if (len == 0 || len > 0x100000)
    {
        shPuts("Length must be 1-1048576.\r\n");
        return;
    }

    // Hold CPU for physical writes.
    bool autoHeld = false;
    if (physical && !cpu->hold)
    {
        cpu->hold = true;
        int timeout = 3000;
        while (!cpu->holdAck && timeout > 0) { sleep_ms(1); timeout--; }
        if (!cpu->holdAck) { cpu->hold = false; shPuts("CPU hold timeout.\r\n"); return; }
        autoHeld = true;
    }

    // Read file into a temporary PSRAM buffer, then copy to target.
    uint8_t *buf = (uint8_t *) CPU_PSRAM(cpu)->RAM;
    // Use a high PSRAM bank area as scratch (bank 63, offset 0).
    uint8_t *scratch = buf + (63 * MEMORY_PAGE_SIZE);
    uint8_t *scratchPtr = scratch;
    int bytesRead = ESP_readFile(fileName, NULL, NULL, NULL,
                                 &scratchPtr, (int) len, false, fileOfs);

    if (bytesRead <= 0)
    {
        shPrintf("Failed to read '%s' (result=%d).\r\n", fileName, bytesRead);
        if (autoHeld) { cpu->hold = false; }
        return;
    }

    shPrintf("Read %d bytes from '%s' (offset %d).\r\n", bytesRead, fileName, fileOfs);

    // Copy to target.
    uint32_t copied = 0;
    for (uint32_t i = 0; i < (uint32_t) bytesRead && i < len; i++)
    {
        uint16_t z80Addr = (uint16_t)((addr + i) & 0xFFFF);

        if (physical)
        {
            cpuOps->writePhysicalMem(cpu, z80Addr, scratch[i]);
            if ((i & 0xFF) == 0xFF)
            {
                cpuOps->refreshDRAM(cpu);
                watchdog_update();
            }
        }
        else
        {
            // Virtual PSRAM bank 0.
            CPU_PSRAM(cpu)->RAM[z80Addr] = scratch[i];
        }
        copied++;
    }

    shPrintf("Loaded %lu bytes to %s %04lX-%04lX.\r\n",
             (unsigned long) copied,
             physical ? "physical" : "virtual",
             (unsigned long) addr,
             (unsigned long)((addr + copied - 1) & 0xFFFF));

    if (physical)
        cpuOps->refreshDRAM(cpu);

    if (autoHeld)
        cpu->hold = false;
}

// ---------------------------------------------------------------------------
// Command: save — save memory to a file on SD card
//   save <p|pf|v> <filename> <addr> <len>
//   p = physical bus read, pf = physical fetch (M1), v = virtual PSRAM bank 0
//   filename is relative to /sdcard/ on the ESP32
// ---------------------------------------------------------------------------
static void cmdSaveFile(t_CPU *cpu, int argc, char **argv)
{
    if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }

    if (argc < 5)
    {
        shPuts("Usage: save <p|pf|v> <filename> <addr> <len>\r\n"
               "  p = physical read, pf = physical fetch (M1), v = virtual PSRAM (full addr, e.g. 0x27D000 = bank 39)\r\n"
               "  filename relative to /sdcard/ on ESP32\r\n");
        return;
    }

    bool physical = (argv[1][0] == 'p' || argv[1][0] == 'P');
    bool fetch = physical && (argv[1][1] == 'f' || argv[1][1] == 'F');
    const char *fileName = argv[2];
    uint32_t addr = (uint32_t) strtoul(argv[3], NULL, 0);
    uint32_t len = (uint32_t) strtoul(argv[4], NULL, 0);

    if (len == 0 || len > 0x10000)
    {
        shPuts("Length must be 1-65536.\r\n");
        return;
    }

    // Hold CPU for physical reads.
    bool autoHeld = false;
    if (physical && !cpu->hold)
    {
        cpu->hold = true;
        int timeout = 3000;
        while (!cpu->holdAck && timeout > 0) { sleep_ms(1); timeout--; }
        if (!cpu->holdAck) { cpu->hold = false; shPuts("CPU hold timeout.\r\n"); return; }
        autoHeld = true;
    }

    // Read memory into scratch buffer.
    uint8_t *buf = (uint8_t *) CPU_PSRAM(cpu)->RAM;
    uint8_t *scratch = buf + (63 * MEMORY_PAGE_SIZE);

    shPrintf("Reading %lu bytes from %s %04lX...\r\n",
             (unsigned long) len,
             fetch ? "physical(fetch)" : physical ? "physical(read)" : "virtual",
             (unsigned long) addr);

    for (uint32_t i = 0; i < len; i++)
    {
        uint16_t z80Addr = (uint16_t)((addr + i) & 0xFFFF);

        if (physical)
        {
            if (fetch)
                scratch[i] = cpuOps->fetchPhysicalMem(cpu, z80Addr);
            else
                scratch[i] = cpuOps->readPhysicalMem(cpu, z80Addr);

            if ((i & 0xFF) == 0xFF)
            {
                cpuOps->refreshDRAM(cpu);
                watchdog_update();
            }
        }
        else
        {
            // Use full 32-bit address for virtual PSRAM access (supports bank > 0).
            scratch[i] = CPU_PSRAM(cpu)->RAM[(addr + i) % sizeof(CPU_PSRAM(cpu)->RAM)];
        }
    }

    if (physical)
        cpuOps->refreshDRAM(cpu);

    // Write to SD card.
    bool ok = ESP_writeFile(fileName, scratch, (int) len);

    if (ok)
        shPrintf("Saved %lu bytes to '%s'.\r\n", (unsigned long) len, fileName);
    else
        shPrintf("Failed to write '%s'.\r\n", fileName);

    if (autoHeld)
        cpu->hold = false;
}

// ===========================================================================
// Phase 2 — In-Circuit Emulation commands
// ===========================================================================

// ---------------------------------------------------------------------------
// Command: dir — list SD card directory
//   dir          — list root directory
//   dir <path>   — list given path (relative to /sdcard/)
// ---------------------------------------------------------------------------
static void cmdDir(t_CPU *cpu, int argc, char **argv)
{
    (void) cpu;
    const char *path = (argc >= 2) ? argv[1] : "";

    // Strip leading '/' — the ESP32 prepends /sdcard/.
    while (*path == '/')
        path++;

    char *dirBuf = s_dirBuf;                      // PSRAM arena (see s_shellPtr).
    int len = ESP_readDir(path, dirBuf, (int) DBGSH_DIRBUF_SIZE);

    if (len < 0)
    {
        shPrintf("Failed to read directory '%s'.\r\n", path);
        return;
    }

    if (len == 0)
    {
        shPrintf("Directory '%s' is empty.\r\n", path);
        return;
    }

    // Output line by line with \r\n conversion.
    shPrintf("Directory: /%s\r\n", path);
    for (int i = 0; i < len; i++)
    {
        if (dirBuf[i] == '\n')
            shPuts("\r\n");
        else
            shWrite(&dirBuf[i], 1);

        if ((i & 0xFF) == 0xFF)
            shFlush();
    }
    if (len > 0 && dirBuf[len - 1] != '\n')
        shPuts("\r\n");
}

// Helper: ensure CPU is held before debug operations that inspect state.
static bool ensureHeld(t_CPU *cpu)
{
    if (cpu->hold && cpu->holdAck)
        return true;
    shPuts("CPU must be held first (use 'hold').\r\n");
    return false;
}

// ---------------------------------------------------------------------------
// Command: bp — set breakpoint
//   bp <addr>
// ---------------------------------------------------------------------------
static void cmdBp(t_CPU *cpu, int argc, char **argv)
{
    if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }
    if (argc < 2) { shPuts("Usage: bp <addr>\r\n"); return; }

    uint16_t addr = (uint16_t) parseAddr(argv[1]);

    // Check for duplicate.
    for (int i = 0; i < DBG_MAX_BP; i++)
    {
        if (cpu->dbgBpUsed[i] && cpu->dbgBpAddr[i] == addr)
        {
            shPrintf("Breakpoint already set at %04X (slot %d).\r\n", addr, i);
            return;
        }
    }

    // Find free slot.
    for (int i = 0; i < DBG_MAX_BP; i++)
    {
        if (!cpu->dbgBpUsed[i])
        {
            cpu->dbgBpAddr[i] = addr;
            cpu->dbgBpUsed[i] = true;
            cpu->dbgBpCount++;
            cpu->dbgBpActive = true;
            shPrintf("Breakpoint %d set at %04X.\r\n", i, addr);
            return;
        }
    }
    shPrintf("All %d breakpoint slots full.\r\n", DBG_MAX_BP);
}

// ---------------------------------------------------------------------------
// Command: bc — clear breakpoint
//   bc <n>   — clear slot n
//   bc *     — clear all
// ---------------------------------------------------------------------------
static void cmdBc(t_CPU *cpu, int argc, char **argv)
{
    if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }
    if (argc < 2) { shPuts("Usage: bc <n|*>\r\n"); return; }

    if (argv[1][0] == '*')
    {
        for (int i = 0; i < DBG_MAX_BP; i++)
            cpu->dbgBpUsed[i] = false;
        cpu->dbgBpCount = 0;
        cpu->dbgBpActive = false;
        shPuts("All breakpoints cleared.\r\n");
        return;
    }

    int slot = (int) strtoul(argv[1], NULL, 0);
    if (slot < 0 || slot >= DBG_MAX_BP)
    {
        shPrintf("Slot must be 0..%d.\r\n", DBG_MAX_BP - 1);
        return;
    }
    if (!cpu->dbgBpUsed[slot])
    {
        shPrintf("Slot %d is empty.\r\n", slot);
        return;
    }
    shPrintf("Breakpoint %d at %04X cleared.\r\n", slot, cpu->dbgBpAddr[slot]);
    cpu->dbgBpUsed[slot] = false;
    cpu->dbgBpCount--;
    if (cpu->dbgBpCount <= 0)
    {
        cpu->dbgBpCount = 0;
        cpu->dbgBpActive = false;
    }
}

// ---------------------------------------------------------------------------
// Command: bl — list breakpoints
// ---------------------------------------------------------------------------
static void cmdBl(t_CPU *cpu, int argc, char **argv)
{
    (void) argc; (void) argv;
    if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }

    shPrintf("Breakpoints (%d active):\r\n", cpu->dbgBpCount);
    for (int i = 0; i < DBG_MAX_BP; i++)
    {
        if (cpu->dbgBpUsed[i])
            shPrintf("  [%d] %04X\r\n", i, cpu->dbgBpAddr[i]);
    }
}

// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// PIO recovery — restart all bus-cycle SMs to recover from a stuck state
// (e.g., cycle SM stuck in cycle_wait because /WAIT is held LOW by the host).
// Clearing FIFOs alone is not enough — the SM must be forced back to its
// start address.
// ---------------------------------------------------------------------------
static void pioRecoverFromStuck(void)
{
    // PIO0: addr (SM0), data (SM1)
    for (uint sm = 0; sm < 2; sm++)
    {
        pio_sm_set_enabled(pio0_hw, sm, false);
        pio_sm_clear_fifos(pio0_hw, sm);
        pio_sm_restart(pio0_hw, sm);
        pio_sm_set_enabled(pio0_hw, sm, true);
    }
    // PIO1: cycle (SM0), busrq (SM1)
    for (uint sm = 0; sm < 2; sm++)
    {
        pio_sm_set_enabled(pio1_hw, sm, false);
        pio_sm_clear_fifos(pio1_hw, sm);
        pio_sm_restart(pio1_hw, sm);
        pio_sm_set_enabled(pio1_hw, sm, true);
    }
    // Small delay for SMs to settle at their start addresses.
    sleep_ms(10);
}

// ---------------------------------------------------------------------------
// Command: step — single-step N instructions (default 1)
//   step [n]
// CPU must be held first.  After stepping, CPU is re-held.
// ---------------------------------------------------------------------------
static void cmdStep(t_CPU *cpu, int argc, char **argv)
{
    if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }
    if (!ensureHeld(cpu)) return;

    // 'step 0' (or 'step *') = continuous single-step trace: keep stepping and
    // printing each instruction until Ctrl-C stops (returning to the held/break
    // state) or a breakpoint is hit.  Space pauses; Space again resumes.
    // Otherwise step N instructions (default 1).
    bool continuous = false;
    int  n = 1;
    if (argc >= 2)
    {
        if (strcmp(argv[1], "0") == 0 || strcmp(argv[1], "*") == 0)
            continuous = true;
        else
        {
            n = (int) strtoul(argv[1], NULL, 0);
            if (n <= 0) n = 1;
        }
    }

    // Clear any previous breakpoint hit.
    cpu->dbgBpHit = false;

    if (continuous)
        shPuts("Continuous step: Ctrl-C = stop, Space = pause/resume.\r\n");

    // Show registers before execution so the user sees the starting point.
    cmdRegs(cpu, 0, NULL);

    // Step one instruction at a time so we can show each one.
    char mnemBuf[128];
    bool stopped = false;
    for (long s = 0; (continuous || s < n) && !stopped; s++)
    {
        watchdog_update();

        // In continuous mode, service USB and poll for Ctrl-C / Space between
        // instructions so the user can stop or pause the trace.
        if (continuous)
        {
            tud_task();
            pollUSBtoUART();
            if (tud_cdc_n_available(DBGSH_CHANNEL))
            {
                uint8_t k;
                tud_cdc_n_read(DBGSH_CHANNEL, &k, 1);
                if (k == 0x03)              // Ctrl-C — stop the trace.
                {
                    shPuts("\r\n^C — stopped.\r\n");
                    break;
                }
                if (k == ' ')               // Space — pause until Space/Ctrl-C.
                {
                    shPuts("\r\n-- paused (Space = resume, Ctrl-C = stop) --\r\n");
                    for (;;)
                    {
                        tud_task();
                        pollUSBtoUART();
                        watchdog_update();
                        if (!tud_cdc_n_available(DBGSH_CHANNEL))
                            continue;
                        uint8_t k2;
                        tud_cdc_n_read(DBGSH_CHANNEL, &k2, 1);
                        if (k2 == 0x03) { shPuts("^C — stopped.\r\n"); stopped = true; break; }
                        if (k2 == ' ')  { shPuts("-- resumed --\r\n"); break; }
                    }
                    if (stopped)
                        break;
                }
            }
        }

        // Record PC before execution.
        uint16_t pc = cpuOps->getPC(cpu);

        // Check if /RESET is LOW before releasing Core 1.  If LOW, the host
        // clock may be gated and the PIO bus cycle in z80_run would hang forever.
        if (!gpio_get(cpuOps->resetPin))
        {
            shPrintf("Cannot step — /RESET is LOW (host in reset). Release IPL switch.\r\n");
            break;
        }

        // Execute one instruction.
        cpu->dbgStepCount = 1;
        cpu->holdAck = false;  // Clear before release — prevents stale true from exiting wait early.
        __dmb();
        cpu->hold = false;

        // Wait for Core 1 to finish the step (it will re-hold).
        int timeout = 3000;
        while (!cpu->holdAck && timeout > 0)
        {
            sleep_ms(1);
            timeout--;
            if ((timeout % 1000) == 0)
                watchdog_update();
        }

        if (timeout <= 0)
        {
            shPrintf("Step timeout at PC=%04X (Core 1 not responding).\r\n",
                     cpuOps->getPC(cpu));
            // Dump PIO state for diagnosis.
            shPrintf("  PIO1 FSTAT=%08lX IRQ=%02X  PIO2 IRQ=%02X\r\n",
                     (unsigned long) pio1_hw->fstat, pio1_hw->irq, pio2_hw->irq);
            shPrintf("  /RESET=%d CLK=%d forceReset=%d\r\n",
                     gpio_get(cpuOps->resetPin), gpio_get(35 /* host clock */),
                     cpu->forceReset);
            shPrintf("  dbgStepCount=%d hold=%d holdAck=%d\r\n",
                     cpu->dbgStepCount, cpu->hold, cpu->holdAck);
            cpu->hold = true;
            // Restart PIO SMs to recover from stuck state (e.g., /WAIT held LOW).
            pioRecoverFromStuck();
            break;
        }

        // Ensure Core 1's writes are visible before reading captured data.
        __dmb();

        // Show the instruction that was just executed, using the opcode
        // captured by the Z80 emulator (no extra bus cycles needed).
        uint8_t op = g_dbgInstrBytes[0];   // Captured by the opcode-fetch callback.
        g_disRead = disReadMapped;
        int len = disasmOne(cpu, pc, mnemBuf, sizeof(mnemBuf));
        disAppendDesc(mnemBuf, sizeof(mnemBuf));
        shPrintf("%04X  %02X", pc, op);
        // Show remaining instruction bytes from mapped memory (CPU is held now).
        for (int b = 1; b < len && b < 4; b++)
            shPrintf(" %02X", disReadMapped(cpu, (uint16_t)(pc + b)));
        for (int b = len; b < 4; b++)
            shPuts("   ");
        shPrintf("  %s\r\n", mnemBuf);

        if (cpu->dbgBpHit)
        {
            shPrintf("Breakpoint hit at %04X.\r\n", cpu->dbgBpHitAddr);
            cpu->dbgBpHit = false;
            break;
        }
    }

    watchdog_update();

    // Show registers after stepping.
    cmdRegs(cpu, 0, NULL);
}

// ---------------------------------------------------------------------------
// Command: next — step OVER the instruction at PC.
// If it is a CALL / conditional CALL / RST / block-repeat (LDIR, CPIR, INIR,
// OTIR, ...), the whole thing is executed and we break on the instruction that
// follows it (its return point), rather than stepping INTO it. For any other
// instruction, step-over is identical to a single step.
//
// Implementation: install a temporary breakpoint at PC+len and let Core 1 run
// (breakpoint mode executes one instruction at a time WITH interrupts enabled)
// until it is reached. Ctrl-C aborts a call that never returns to PC+len.
// ---------------------------------------------------------------------------
static void cmdNext(t_CPU *cpu, int argc, char **argv)
{
    (void) argc; (void) argv;
    if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }
    if (!ensureHeld(cpu)) return;

    cpu->dbgBpHit = false;

    uint16_t pc = cpuOps->getPC(cpu);
    g_disRead = disReadMapped;

    // Classify the instruction at PC and, for "call-like" ones, its length. Both are CPU-specific
    // (a Z80 has CALL, RST and the block-repeat instructions; a 6502 has only JSR), so the decision
    // comes from the ops table. Four bytes is enough for the longest instruction either CPU has.
    uint8_t opBytes[4];
    for (int i = 0; i < 4; i++)
        opBytes[i] = disReadMapped(cpu, (uint16_t) (pc + i));
    bool callLike = cpuOps->isCall(opBytes);
    int  len      = callLike ? cpuOps->instrLen(opBytes) : 0;

    // Nothing to step over -> behave exactly like a single step.
    if (!callLike)
    {
        cmdStep(cpu, 0, NULL);
        return;
    }

    // Don't release Core 1 into a bus cycle while the host is held in reset.
    if (!gpio_get(cpuOps->resetPin))
    {
        shPrintf("Cannot step over — /RESET is LOW (host in reset). Release IPL switch.\r\n");
        return;
    }

    uint16_t retAddr = (uint16_t)(pc + len);
    char     mnemBuf[128];
    disasmOne(cpu, pc, mnemBuf, sizeof(mnemBuf));

    // Find a free breakpoint slot for the temporary return breakpoint.
    int tmpSlot = -1;
    for (int i = 0; i < DBG_MAX_BP; i++)
        if (!cpu->dbgBpUsed[i]) { tmpSlot = i; break; }
    if (tmpSlot < 0)
    {
        shPuts("No free breakpoint slot for step-over (clear one with 'bc'); single-stepping.\r\n");
        cmdStep(cpu, 0, NULL);
        return;
    }

    shPrintf("Step over %04X  %s   -> break at %04X (Ctrl-C aborts)\r\n", pc, mnemBuf, retAddr);

    // Install the temporary breakpoint and release Core 1.
    cpu->dbgBpAddr[tmpSlot] = retAddr;
    cpu->dbgBpUsed[tmpSlot] = true;
    cpu->dbgBpActive        = true;
    cpu->dbgStepCount       = 0;
    cpu->holdAck            = false;
    __dmb();
    cpu->hold = false;

    // Wait for the return breakpoint (Core 1 re-holds), feeding the watchdog and
    // honouring Ctrl-C to abort a call that never comes back.
    bool aborted = false;
    while (!cpu->holdAck)
    {
        tud_task();
        pollUSBtoUART();
        watchdog_update();
        if (tud_cdc_n_available(DBGSH_CHANNEL))
        {
            uint8_t k;
            tud_cdc_n_read(DBGSH_CHANNEL, &k, 1);
            if (k == 0x03)                     // Ctrl-C — halt wherever we are.
            {
                cpu->hold = true;
                __dmb();
                int t = 3000;
                while (!cpu->holdAck && t-- > 0) { sleep_ms(1); if ((t % 1000) == 0) watchdog_update(); }
                aborted = true;
                shPuts("\r\n^C — step-over aborted.\r\n");
                break;
            }
        }
    }
    __dmb();

    // Remove the temporary breakpoint; keep breakpoints active only if the user
    // still has some of their own set.
    cpu->dbgBpUsed[tmpSlot] = false;
    bool anyBp = false;
    for (int i = 0; i < DBG_MAX_BP; i++)
        if (cpu->dbgBpUsed[i]) { anyBp = true; break; }
    cpu->dbgBpActive = anyBp;

    if (!aborted)
    {
        if (cpu->dbgBpHit && cpu->dbgBpHitAddr != retAddr)
            shPrintf("Breakpoint hit at %04X (before the call returned).\r\n", cpu->dbgBpHitAddr);
        else
            shPrintf("Returned to %04X.\r\n", retAddr);
        cpu->dbgBpHit = false;
    }

    watchdog_update();
    cmdRegs(cpu, 0, NULL);
}

// ---------------------------------------------------------------------------
// Command: go — continue execution (release hold, optionally until breakpoint)
// ---------------------------------------------------------------------------
static void cmdGo(t_CPU *cpu, int argc, char **argv)
{
    (void) argc; (void) argv;
    if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }

    cpu->dbgBpHit = false;
    cpu->dbgStepCount = 0;
    cpu->holdAck = false;
    __dmb();
    cpu->hold = false;
    shPrintf("Running.%s\r\n", cpu->dbgBpActive ? " (breakpoints active)" : "");
}

// ---------------------------------------------------------------------------
// Command: break — halt the running Z80 and show where it stopped.
// 'hold' just pauses Core 1 silently; 'break' pauses AND reports the current
// PC, the instruction about to execute, and the full register set, so you can
// see exactly where execution is (e.g. when it's stuck looping) and then
// 'step' or inspect.  Use 'go'/'cont' to resume normal execution.
// ---------------------------------------------------------------------------
static void cmdBreak(t_CPU *cpu, int argc, char **argv)
{
    (void) argc;
    (void) argv;

    if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }

    // Pause Core 1 if it isn't already held (re-issuing break when already
    // broken just re-shows the state, which is handy).
    if (!(cpu->hold && cpu->holdAck))
    {
        cpu->hold = true;
        int timeout = 3000;
        while (!cpu->holdAck && timeout > 0)
        {
            sleep_ms(1);
            timeout--;
        }
        if (!cpu->holdAck)
        {
            shPrintf("Timeout waiting for break — the %s may be in reset or the host clock is gated.\r\n", cpuOps->name);
            cpu->hold = false;
            return;
        }
    }

    // Make Core 1's register/PC writes visible before we read them.
    __dmb();

    // Show where the Z80 stopped: PC + the instruction it is about to run.
    uint16_t pc = cpuOps->getPC(cpu);
    char mnemBuf[128];
    g_disRead = disReadMapped;
    int len = disasmOne(cpu, pc, mnemBuf, sizeof(mnemBuf));
    disAppendDesc(mnemBuf, sizeof(mnemBuf));
    shPrintf("\r\nBroke at PC=%04X:  ", pc);
    for (int b = 0; b < len && b < 4; b++)
        shPrintf("%02X ", disReadMapped(cpu, (uint16_t)(pc + b)));
    for (int b = len; b < 4; b++)
        shPuts("   ");
    shPrintf(" %s\r\n", mnemBuf);

    // Full register dump, then a hint at the next actions.
    cmdRegs(cpu, 0, NULL);
    shPuts("Use 'step [n]' to single-step, 'go'/'cont' to resume.\r\n");
}

// ---------------------------------------------------------------------------
// Disassembly memory sources
// ---------------------------------------------------------------------------
// The decoder itself is CPU-specific and reached through cpuOps->disasmOne; what follows are the
// memory views it can be pointed at. g_disRead selects one, so 'dis', 'dis p', 'dis v' and the
// real-time trace all share a single decoder.
//
// (Two unused 256-entry tables, mainMnemonics[] and mainLengths[], stood here as leftovers from an
// earlier table-driven design. They were never populated or read, and cost ~2KB of BSS in every
// build, so they have been removed.)

// Default: read from virtual PSRAM bank 0 (the current memory map flat address).
static uint8_t disReadVirtual(t_CPU *cpu, uint16_t addr)
{
    return CPU_PSRAM(cpu)->RAM[addr % (MEMORY_PAGE_BANKS * MEMORY_PAGE_SIZE)];
}

// Read from a specific virtual PSRAM bank (set via g_disBank).
static uint8_t g_disBank = 0;
static uint8_t disReadBanked(t_CPU *cpu, uint16_t addr)
{
    uint32_t offset = ((uint32_t) g_disBank * MEMORY_PAGE_SIZE) + addr;
    return CPU_PSRAM(cpu)->RAM[offset % (MEMORY_PAGE_BANKS * MEMORY_PAGE_SIZE)];
}

// Read from physical host memory via Z80 bus.
static uint8_t disReadPhysical(t_CPU *cpu, uint16_t addr)
{
    if (!gpio_get(cpuOps->resetPin))
        return 0xFF;
    return cpuOps->readPhysicalMem(cpu, addr);
}

// Read using the Z80's current memory map — follows _membankPtr to resolve
// physical vs virtual automatically.  CPU must be held for physical reads.
static uint8_t disReadMapped(t_CPU *cpu, uint16_t addr)
{
    uint32_t mbp = CPU_MEMBANKPTR(cpu)[addr / MEMORY_BLOCK_SIZE];
    uint8_t memType = (mbp >> 24) & 0xFF;

    // A per-address (PTR) block - a memory-mapped I/O page, the Apple I ACI's $C000-$C1FF, the BBC's
    // SHEILA page: both engines key memPtr directly by the address, so follow it to the entry.
    if (memType == MEMBANK_TYPE_PTR)
    {
        mbp     = CPU_PSRAM(cpu)->memPtr[addr];
        memType = (mbp >> 24) & 0xFF;
    }

    if (memType & (MEMBANK_TYPE_PHYSICAL | MEMBANK_TYPE_PHYSICAL_VRAM | MEMBANK_TYPE_PHYSICAL_HW))
    {
        // If /RESET is currently LOW, the host clock may be gated and the PIO
        // bus cycle would hang forever waiting for a clock edge.  Return 0xFF
        // (floating bus) instead.
        if (!gpio_get(cpuOps->resetPin))
            return 0xFF;
        return cpuOps->readPhysicalMem(cpu, addr);
    }

    if (memType & (MEMBANK_TYPE_RAM | MEMBANK_TYPE_VRAM | MEMBANK_TYPE_ROM))
    {
        uint32_t ramAddr = (mbp & 0x7FFFFF);
        uint16_t blockAddr = (addr & (MEMORY_BLOCK_SIZE - 1));
        return CPU_PSRAM(cpu)->RAM[(ramAddr + blockAddr) % (MEMORY_PAGE_BANKS * MEMORY_PAGE_SIZE)];
    }

    // FUNC or PTR types — fall back to zero (can't safely call function pointers from Core 0).
    return 0x00;
}

// Write a byte using the Z80's current memory map.  CPU must be held.
static void memWriteMapped(t_CPU *cpu, uint16_t addr, uint8_t data)
{
    uint32_t mbp = CPU_MEMBANKPTR(cpu)[addr / MEMORY_BLOCK_SIZE];
    uint8_t memType = (mbp >> 24) & 0xFF;

    if (memType & (MEMBANK_TYPE_PHYSICAL | MEMBANK_TYPE_PHYSICAL_VRAM | MEMBANK_TYPE_PHYSICAL_HW))
    {
        cpuOps->writePhysicalMem(cpu, addr, data);
        return;
    }
    if (memType & (MEMBANK_TYPE_RAM | MEMBANK_TYPE_VRAM))
    {
        uint32_t ramAddr = (mbp & 0x7FFFFF);
        uint16_t blockAddr = (addr & (MEMORY_BLOCK_SIZE - 1));
        CPU_PSRAM(cpu)->RAM[(ramAddr + blockAddr) % (MEMORY_PAGE_BANKS * MEMORY_PAGE_SIZE)] = data;
    }
    // ROM / FUNC / PTR — silently ignore writes.
}

#ifdef TARGET_CPU_Z80
// One-line descriptions for the disassembly ('dis' appends "; <description>"; 'disdesc' toggles).
// Written for a reader who does not know the Z80: the operands are read as well as the mnemonic, so
// a conditional jump names its condition and the flag behind it, a load says what goes where, an
// I/O instruction names the port. Cold path - display only; the text is built in a static buffer.
static const struct { const char *mnem; const char *desc; } z80MnemonicDescs[] = {
    {"nop",  "No operation"},                                   {"halt", "Halt until an interrupt"},
    {"di",   "Disable interrupts"},                             {"ei",   "Enable interrupts"},
    {"exx",  "Swap BC,DE,HL with the alternate set BC',DE',HL'"},
    {"daa",  "Decimal (BCD) adjust A after add/subtract"},      {"cpl",  "Complement A (invert all bits)"},
    {"neg",  "Negate A (A = 0 - A)"},                           {"ccf",  "Complement (invert) the carry flag"},
    {"scf",  "Set the carry flag"},                             {"rlca", "Rotate A left circular (bit 7 -> bit 0 and carry)"},
    {"rla",  "Rotate A left through carry"},                    {"rrca", "Rotate A right circular (bit 0 -> bit 7 and carry)"},
    {"rra",  "Rotate A right through carry"},                   {"rld",  "Rotate BCD digits left between A and (HL)"},
    {"rrd",  "Rotate BCD digits right between A and (HL)"},     {"ldi",  "Copy (HL) to (DE), HL++ DE++ BC--"},
    {"ldir", "Copy BC bytes (HL) to (DE), incrementing (block move)"},
    {"ldd",  "Copy (HL) to (DE), HL-- DE-- BC--"},              {"lddr", "Copy BC bytes (HL) to (DE), decrementing (block move)"},
    {"cpi",  "Compare A with (HL), HL++ BC--"},                 {"cpir", "Search up from (HL) for A, up to BC bytes"},
    {"cpd",  "Compare A with (HL), HL-- BC--"},                 {"cpdr", "Search down from (HL) for A, up to BC bytes"},
    {"ini",  "Input from port (C) to (HL), HL++ B--"},          {"inir", "Input B bytes from port (C) to (HL), incrementing"},
    {"ind",  "Input from port (C) to (HL), HL-- B--"},          {"indr", "Input B bytes from port (C) to (HL), decrementing"},
    {"outi", "Output (HL) to port (C), HL++ B--"},              {"otir", "Output B bytes from (HL) to port (C), incrementing"},
    {"outd", "Output (HL) to port (C), HL-- B--"},              {"otdr", "Output B bytes from (HL) to port (C), decrementing"},
    {"reti", "Return from interrupt (signals the Z80 peripherals)"},
    {"retn", "Return from non-maskable interrupt"},
};

// Condition code -> words, with the flag it tests.
static const char *z80CondText(const char *cc)
{
    if (strcmp(cc, "nz") == 0) return ("not zero (Z clear)");
    if (strcmp(cc, "z")  == 0) return ("zero (Z set)");
    if (strcmp(cc, "nc") == 0) return ("no carry (C clear)");
    if (strcmp(cc, "c")  == 0) return ("carry (C set)");
    if (strcmp(cc, "po") == 0) return ("parity odd / no overflow (P/V clear)");
    if (strcmp(cc, "pe") == 0) return ("parity even / overflow (P/V set)");
    if (strcmp(cc, "p")  == 0) return ("positive (S clear)");
    if (strcmp(cc, "m")  == 0) return ("negative (S set)");
    return (NULL);
}

// An operand in words: "(HL)" -> "the byte at (HL)", "(1234H)" -> "memory 1234H", "12H" -> "12H", "A" -> "A".
// 'word' = a 16-bit transfer, so a memory operand is "the word at".
static void z80OperandText(const char *op, bool word, char *out, int outLen)
{
    size_t n = strlen(op);
    if (n >= 3 && op[0] == '(' && op[n - 1] == ')')
    {
        bool reg = !((op[1] >= '0' && op[1] <= '9'));
        snprintf(out, (size_t) outLen, "%s %.*s", reg ? (word ? "the word at" : "the byte at") : (word ? "memory word" : "memory byte"),
                 reg ? (int) n : (int) n - 2, reg ? op : op + 1);
    }
    else
        snprintf(out, (size_t) outLen, "%s", op);
}

static bool z80IsPair(const char *op)
{
    return (strcmp(op, "bc") == 0 || strcmp(op, "de") == 0 || strcmp(op, "hl") == 0 || strcmp(op, "sp") == 0 ||
            strcmp(op, "ix") == 0 || strcmp(op, "iy") == 0 || strcmp(op, "af") == 0);
}

static const char *z80MnemonicDesc(const char *line)
{
    static char out[128];
    char mnem[8], ops[40], lc[40], a[40], b[40], ta[48], tb[48];
    int  n = 0;

    while (*line == ' ')
        line++;
    while (((*line >= 'a' && *line <= 'z') || (*line >= 'A' && *line <= 'Z')) && n < (int) sizeof(mnem) - 1)
        mnem[n++] = (char) ((*line >= 'A' && *line <= 'Z') ? *line++ + ('a' - 'A') : *line++);   // the decoder prints upper case.
    mnem[n] = '\0';
    if (n == 0)
        return (NULL);
    while (*line == ' ')
        line++;
    strncpy(ops, line, sizeof(ops) - 1);
    ops[sizeof(ops) - 1] = '\0';
    for (char *p = ops + strlen(ops); p > ops && (p[-1] == ' ' || p[-1] == '\r' || p[-1] == '\n'); p--)
        p[-1] = '\0';
    // Lower-case copy for matching registers/conditions; the printed form stays for the text.
    for (n = 0; ops[n]; n++)
        lc[n] = (char) ((ops[n] >= 'A' && ops[n] <= 'Z') ? ops[n] + ('a' - 'A') : ops[n]);
    lc[n] = '\0';
    // Split "x,y" at the top-level comma.
    a[0] = b[0] = '\0';
    {
        char *comma = strchr(lc, ',');
        if (comma)
        {
            snprintf(a, sizeof(a), "%.*s", (int) (comma - lc), lc);
            snprintf(b, sizeof(b), "%s", comma + 1);
        }
        else
            snprintf(a, sizeof(a), "%s", lc);
    }
    const char *pa = ops, *pb = strchr(ops, ',') ? strchr(ops, ',') + 1 : "";   // as printed.
    char        paBuf[40];
    snprintf(paBuf, sizeof(paBuf), "%.*s", (int) (strchr(ops, ',') ? strchr(ops, ',') - ops : (long) strlen(ops)), pa);
    pa = paBuf;

    #define DESC(...) do { snprintf(out, sizeof(out), __VA_ARGS__); return (out); } while (0)
    if (strcmp(mnem, "jp") == 0 || strcmp(mnem, "jr") == 0 || strcmp(mnem, "call") == 0)
    {
        const char *verb = (mnem[0] == 'c') ? "Call subroutine at" : (mnem[1] == 'r') ? "Jump (relative) to" : "Jump to";
        const char *cc   = b[0] ? z80CondText(a) : NULL;
        if (b[0] && cc)
            DESC("%s %s if %s", verb, pb, cc);
        if (a[0] == '(')
            DESC("Jump to the address held in %.*s", (int) strlen(pa) - 2, pa + 1);
        DESC("%s %s%s", verb, pa, mnem[0] == 'c' ? " (pushes the return address)" : "");
    }
    if (strcmp(mnem, "ret") == 0)
    {
        const char *cc = a[0] ? z80CondText(a) : NULL;
        if (cc)
            DESC("Return from subroutine if %s", cc);
        DESC("Return from subroutine (pop PC)");
    }
    if (strcmp(mnem, "djnz") == 0)
        DESC("Decrement B, jump to %s if B is not yet zero (loop)", pa);
    if (strcmp(mnem, "rst") == 0)
        DESC("Restart: call the fixed vector at %s", pa);
    if (strcmp(mnem, "im") == 0)
        DESC("Set interrupt mode %s", pa);
    if (strcmp(mnem, "ld") == 0)
    {
        bool word = z80IsPair(a) || z80IsPair(b) || (b[0] && b[0] != '(' && strlen(b) >= 5);
        z80OperandText(pa, word, ta, sizeof(ta));
        z80OperandText(pb, word, tb, sizeof(tb));
        if (a[0] == '(')
            DESC("Store %s into %s", tb, ta);
        DESC("Load %s with %s", ta, tb);
    }
    if (strcmp(mnem, "push") == 0)
        DESC("Push %s onto the stack", pa);
    if (strcmp(mnem, "pop") == 0)
        DESC("Pop %s from the stack", pa);
    if (strcmp(mnem, "ex") == 0)
    {
        if (strcmp(a, "af") == 0)       DESC("Swap AF with the alternate AF'");
        if (strcmp(a, "(sp)") == 0)     DESC("Swap %s with the word on top of the stack", pb);
        DESC("Swap %s and %s", pa, pb);
    }
    if (strcmp(mnem, "inc") == 0 || strcmp(mnem, "dec") == 0)
    {
        z80OperandText(pa, z80IsPair(a), ta, sizeof(ta));
        DESC("%s %s by 1", mnem[0] == 'i' ? "Increment" : "Decrement", ta);
    }
    if (strcmp(mnem, "add") == 0 || strcmp(mnem, "adc") == 0 || strcmp(mnem, "sub") == 0 || strcmp(mnem, "sbc") == 0)
    {
        // 8-bit forms print "A,x" or just "x" (SUB); 16-bit forms "HL,rr".
        const char *dst = b[0] ? pa : "A";
        const char *src = b[0] ? pb : pa;
        z80OperandText(src, b[0] && z80IsPair(a), tb, sizeof(tb));
        if (mnem[0] == 'a')
            DESC("Add %s%s to %s", tb, mnem[1] == 'd' && mnem[2] == 'c' ? " plus carry" : "", dst);
        DESC("Subtract %s%s from %s", tb, mnem[1] == 'b' ? " plus carry" : "", dst);
    }
    if (strcmp(mnem, "and") == 0 || strcmp(mnem, "or") == 0 || strcmp(mnem, "xor") == 0)
    {
        z80OperandText(b[0] ? pb : pa, false, tb, sizeof(tb));
        DESC("A = A %s %s (bitwise)", mnem[0] == 'a' ? "AND" : mnem[0] == 'o' ? "OR" : "XOR", tb);
    }
    if (strcmp(mnem, "cp") == 0)
    {
        z80OperandText(b[0] ? pb : pa, false, tb, sizeof(tb));
        DESC("Compare A with %s (sets flags only, Z = equal)", tb);
    }
    if (strcmp(mnem, "bit") == 0 || strcmp(mnem, "set") == 0 || strcmp(mnem, "res") == 0)
    {
        z80OperandText(pb, false, tb, sizeof(tb));
        if (mnem[0] == 'b') DESC("Test bit %s of %s (Z set if the bit is 0)", pa, tb);
        if (mnem[0] == 's') DESC("Set bit %s of %s to 1", pa, tb);
        DESC("Reset bit %s of %s to 0", pa, tb);
    }
    if (strcmp(mnem, "in") == 0)
    {
        if (strcmp(b, "(c)") == 0) DESC("Input from port (C) into %s", pa);
        DESC("Input from port %.*s into %s", (int) strlen(pb) - 2, pb + 1, pa);
    }
    if (strcmp(mnem, "out") == 0)
    {
        if (strcmp(a, "(c)") == 0) DESC("Output %s to port (C)", pb);
        DESC("Output %s to port %.*s", pb, (int) strlen(pa) - 2, pa + 1);
    }
    {
        static const struct { const char *m; const char *d; } rot[] = {
            {"rlc", "Rotate %s left circular (bit 7 -> bit 0 and carry)"}, {"rrc", "Rotate %s right circular (bit 0 -> bit 7 and carry)"},
            {"rl",  "Rotate %s left through carry"},                        {"rr",  "Rotate %s right through carry"},
            {"sla", "Shift %s left, 0 into bit 0 (x2)"},                    {"sra", "Shift %s right, sign kept (/2 signed)"},
            {"srl", "Shift %s right, 0 into bit 7 (/2 unsigned)"},          {"sll", "Shift %s left, 1 into bit 0 (undocumented)"},
        };
        for (unsigned k = 0; k < sizeof(rot) / sizeof(rot[0]); k++)
            if (strcmp(mnem, rot[k].m) == 0)
            {
                z80OperandText(pa, false, ta, sizeof(ta));
                DESC(rot[k].d, ta);
            }
    }
    #undef DESC
    for (unsigned k = 0; k < sizeof(z80MnemonicDescs) / sizeof(z80MnemonicDescs[0]); k++)
        if (strcmp(z80MnemonicDescs[k].mnem, mnem) == 0)
            return (z80MnemonicDescs[k].desc);
    return (NULL);
}

// Z80 instruction decoder — reached through cpuOps->disasmOne. The read callback is supplied by
// the caller so the same decoder serves the physical, banked and raw memory views.
static int z80DisasmOneRaw(t_CPU *cpu, uint16_t addr, t_CpuDisRead rd, char *buf, int bufLen)
{
    #define RBYTE(a) (rd(cpu, (uint16_t)(a)))

    uint8_t op = RBYTE(addr);
    uint8_t op2, d;
    int16_t rel;
    int len = 1;

    // CB prefix: bit operations — all are 2 bytes.
    if (op == 0xCB)
    {
        op2 = RBYTE(addr + 1);
        static const char *cbOps[] = {"rlc","rrc","rl","rr","sla","sra","sll","srl"};
        static const char *cbBit[] = {"bit","res","set"};
        static const char *regs8[] = {"b","c","d","e","h","l","(hl)","a"};
        if (op2 < 0x40)
            snprintf(buf, bufLen, "%s %s", cbOps[op2 >> 3], regs8[op2 & 7]);
        else
            snprintf(buf, bufLen, "%s %d,%s", cbBit[(op2 >> 6) - 1], (op2 >> 3) & 7, regs8[op2 & 7]);
        return 2;
    }

    // DD/FD prefix: IX/IY instructions.
    if (op == 0xDD || op == 0xFD)
    {
        const char *xy = (op == 0xDD) ? "ix" : "iy";
        op2 = RBYTE(addr + 1);
        if (op2 == 0xCB)
        {
            d = RBYTE(addr + 2);
            uint8_t op3 = RBYTE(addr + 3);
            static const char *cbBit2[] = {"bit","res","set"};
            if (op3 >= 0x40)
                snprintf(buf, bufLen, "%s %d,(%s%+d)", cbBit2[(op3 >> 6) - 1], (op3 >> 3) & 7, xy, (int8_t) d);
            else
                snprintf(buf, bufLen, "?DDCB%02X%02X", d, op3);
            return 4;
        }
        if (op2 == 0x21) { snprintf(buf, bufLen, "ld %s,%04Xh", xy, RBYTE(addr+2) | (RBYTE(addr+3) << 8)); return 4; }
        if (op2 == 0x22) { snprintf(buf, bufLen, "ld (%04Xh),%s", RBYTE(addr+2) | (RBYTE(addr+3) << 8), xy); return 4; }
        if (op2 == 0x2A) { snprintf(buf, bufLen, "ld %s,(%04Xh)", xy, RBYTE(addr+2) | (RBYTE(addr+3) << 8)); return 4; }
        if (op2 == 0x36) { snprintf(buf, bufLen, "ld (%s%+d),%02Xh", xy, (int8_t) RBYTE(addr+2), RBYTE(addr+3)); return 4; }
        if (op2 == 0x23) { snprintf(buf, bufLen, "inc %s", xy); return 2; }
        if (op2 == 0x2B) { snprintf(buf, bufLen, "dec %s", xy); return 2; }
        if (op2 == 0xE1) { snprintf(buf, bufLen, "pop %s", xy); return 2; }
        if (op2 == 0xE5) { snprintf(buf, bufLen, "push %s", xy); return 2; }
        if (op2 == 0xE9) { snprintf(buf, bufLen, "jp (%s)", xy); return 2; }
        if (op2 == 0xF9) { snprintf(buf, bufLen, "ld sp,%s", xy); return 2; }
        if (op2 == 0xE3) { snprintf(buf, bufLen, "ex (sp),%s", xy); return 2; }
        if (op2 == 0x09 || op2 == 0x19 || op2 == 0x29 || op2 == 0x39)
        {
            static const char *rp[] = {"bc","de","??","sp"};
            int r = (op2 >> 4) & 3;
            snprintf(buf, bufLen, "add %s,%s", xy, r == 2 ? xy : rp[r]);
            return 2;
        }
        // Indexed load/store with displacement: 0x46,0x4E,...,0x70-0x77 etc.
        if ((op2 & 0xC7) == 0x46) { d = RBYTE(addr+2); static const char *r8[] = {"b","c","d","e","h","l","?","a"}; snprintf(buf, bufLen, "ld %s,(%s%+d)", r8[(op2>>3)&7], xy, (int8_t)d); return 3; }
        if ((op2 & 0xF8) == 0x70) { d = RBYTE(addr+2); static const char *r8s[] = {"b","c","d","e","h","l","?","a"}; snprintf(buf, bufLen, "ld (%s%+d),%s", xy, (int8_t)d, r8s[op2&7]); return 3; }
        if (op2 == 0x86) { d = RBYTE(addr+2); snprintf(buf, bufLen, "add a,(%s%+d)", xy, (int8_t)d); return 3; }
        if (op2 == 0x8E) { d = RBYTE(addr+2); snprintf(buf, bufLen, "adc a,(%s%+d)", xy, (int8_t)d); return 3; }
        if (op2 == 0x96) { d = RBYTE(addr+2); snprintf(buf, bufLen, "sub (%s%+d)", xy, (int8_t)d); return 3; }
        if (op2 == 0x9E) { d = RBYTE(addr+2); snprintf(buf, bufLen, "sbc a,(%s%+d)", xy, (int8_t)d); return 3; }
        if (op2 == 0xA6) { d = RBYTE(addr+2); snprintf(buf, bufLen, "and (%s%+d)", xy, (int8_t)d); return 3; }
        if (op2 == 0xAE) { d = RBYTE(addr+2); snprintf(buf, bufLen, "xor (%s%+d)", xy, (int8_t)d); return 3; }
        if (op2 == 0xB6) { d = RBYTE(addr+2); snprintf(buf, bufLen, "or (%s%+d)", xy, (int8_t)d); return 3; }
        if (op2 == 0xBE) { d = RBYTE(addr+2); snprintf(buf, bufLen, "cp (%s%+d)", xy, (int8_t)d); return 3; }
        if (op2 == 0x34) { d = RBYTE(addr+2); snprintf(buf, bufLen, "inc (%s%+d)", xy, (int8_t)d); return 3; }
        if (op2 == 0x35) { d = RBYTE(addr+2); snprintf(buf, bufLen, "dec (%s%+d)", xy, (int8_t)d); return 3; }
        snprintf(buf, bufLen, "?%02X%02X", op, op2);
        return 2;
    }

    // ED prefix: extended instructions.
    if (op == 0xED)
    {
        op2 = RBYTE(addr + 1);
        switch (op2)
        {
            case 0x40: snprintf(buf, bufLen, "in b,(c)"); return 2;
            case 0x41: snprintf(buf, bufLen, "out (c),b"); return 2;
            case 0x42: snprintf(buf, bufLen, "sbc hl,bc"); return 2;
            case 0x43: snprintf(buf, bufLen, "ld (%04Xh),bc", RBYTE(addr+2)|(RBYTE(addr+3)<<8)); return 4;
            case 0x44: snprintf(buf, bufLen, "neg"); return 2;
            case 0x45: snprintf(buf, bufLen, "retn"); return 2;
            case 0x46: snprintf(buf, bufLen, "im 0"); return 2;
            case 0x47: snprintf(buf, bufLen, "ld i,a"); return 2;
            case 0x48: snprintf(buf, bufLen, "in c,(c)"); return 2;
            case 0x49: snprintf(buf, bufLen, "out (c),c"); return 2;
            case 0x4A: snprintf(buf, bufLen, "adc hl,bc"); return 2;
            case 0x4B: snprintf(buf, bufLen, "ld bc,(%04Xh)", RBYTE(addr+2)|(RBYTE(addr+3)<<8)); return 4;
            case 0x4D: snprintf(buf, bufLen, "reti"); return 2;
            case 0x4F: snprintf(buf, bufLen, "ld r,a"); return 2;
            case 0x50: snprintf(buf, bufLen, "in d,(c)"); return 2;
            case 0x51: snprintf(buf, bufLen, "out (c),d"); return 2;
            case 0x52: snprintf(buf, bufLen, "sbc hl,de"); return 2;
            case 0x53: snprintf(buf, bufLen, "ld (%04Xh),de", RBYTE(addr+2)|(RBYTE(addr+3)<<8)); return 4;
            case 0x56: snprintf(buf, bufLen, "im 1"); return 2;
            case 0x57: snprintf(buf, bufLen, "ld a,i"); return 2;
            case 0x58: snprintf(buf, bufLen, "in e,(c)"); return 2;
            case 0x59: snprintf(buf, bufLen, "out (c),e"); return 2;
            case 0x5A: snprintf(buf, bufLen, "adc hl,de"); return 2;
            case 0x5B: snprintf(buf, bufLen, "ld de,(%04Xh)", RBYTE(addr+2)|(RBYTE(addr+3)<<8)); return 4;
            case 0x5E: snprintf(buf, bufLen, "im 2"); return 2;
            case 0x5F: snprintf(buf, bufLen, "ld a,r"); return 2;
            case 0x60: snprintf(buf, bufLen, "in h,(c)"); return 2;
            case 0x61: snprintf(buf, bufLen, "out (c),h"); return 2;
            case 0x62: snprintf(buf, bufLen, "sbc hl,hl"); return 2;
            case 0x63: snprintf(buf, bufLen, "ld (%04Xh),hl", RBYTE(addr+2)|(RBYTE(addr+3)<<8)); return 4;
            case 0x67: snprintf(buf, bufLen, "rrd"); return 2;
            case 0x68: snprintf(buf, bufLen, "in l,(c)"); return 2;
            case 0x69: snprintf(buf, bufLen, "out (c),l"); return 2;
            case 0x6A: snprintf(buf, bufLen, "adc hl,hl"); return 2;
            case 0x6B: snprintf(buf, bufLen, "ld hl,(%04Xh)", RBYTE(addr+2)|(RBYTE(addr+3)<<8)); return 4;
            case 0x6F: snprintf(buf, bufLen, "rld"); return 2;
            case 0x72: snprintf(buf, bufLen, "sbc hl,sp"); return 2;
            case 0x73: snprintf(buf, bufLen, "ld (%04Xh),sp", RBYTE(addr+2)|(RBYTE(addr+3)<<8)); return 4;
            case 0x78: snprintf(buf, bufLen, "in a,(c)"); return 2;
            case 0x79: snprintf(buf, bufLen, "out (c),a"); return 2;
            case 0x7A: snprintf(buf, bufLen, "adc hl,sp"); return 2;
            case 0x7B: snprintf(buf, bufLen, "ld sp,(%04Xh)", RBYTE(addr+2)|(RBYTE(addr+3)<<8)); return 4;
            case 0xA0: snprintf(buf, bufLen, "ldi"); return 2;
            case 0xA1: snprintf(buf, bufLen, "cpi"); return 2;
            case 0xA2: snprintf(buf, bufLen, "ini"); return 2;
            case 0xA3: snprintf(buf, bufLen, "outi"); return 2;
            case 0xA8: snprintf(buf, bufLen, "ldd"); return 2;
            case 0xA9: snprintf(buf, bufLen, "cpd"); return 2;
            case 0xAA: snprintf(buf, bufLen, "ind"); return 2;
            case 0xAB: snprintf(buf, bufLen, "outd"); return 2;
            case 0xB0: snprintf(buf, bufLen, "ldir"); return 2;
            case 0xB1: snprintf(buf, bufLen, "cpir"); return 2;
            case 0xB2: snprintf(buf, bufLen, "inir"); return 2;
            case 0xB3: snprintf(buf, bufLen, "otir"); return 2;
            case 0xB8: snprintf(buf, bufLen, "lddr"); return 2;
            case 0xB9: snprintf(buf, bufLen, "cpdr"); return 2;
            case 0xBA: snprintf(buf, bufLen, "indr"); return 2;
            case 0xBB: snprintf(buf, bufLen, "otdr"); return 2;
            default:   snprintf(buf, bufLen, "?ED%02X", op2); return 2;
        }
    }

    // Main unprefixed opcodes — table driven.
    {
        static const char *r8[]  = {"b","c","d","e","h","l","(hl)","a"};
        static const char *rp[]  = {"bc","de","hl","sp"};
        static const char *rp2[] = {"bc","de","hl","af"};
        static const char *cc[]  = {"nz","z","nc","c","po","pe","p","m"};
        static const char *alu[] = {"add a,","adc a,","sub ","sbc a,","and ","xor ","or ","cp "};

        uint8_t x = (op >> 6) & 3, y = (op >> 3) & 7, z = op & 7, p = (y >> 1) & 3, q = y & 1;
        uint16_t nn;

        switch (x)
        {
            case 0:
                switch (z)
                {
                    case 0:
                        if (y == 0) { snprintf(buf, bufLen, "nop"); return 1; }
                        if (y == 1) { snprintf(buf, bufLen, "ex af,af'"); return 1; }
                        if (y == 2) { rel = (int8_t) RBYTE(addr+1); snprintf(buf, bufLen, "djnz %04Xh", (uint16_t)(addr+2+rel)); return 2; }
                        if (y == 3) { rel = (int8_t) RBYTE(addr+1); snprintf(buf, bufLen, "jr %04Xh", (uint16_t)(addr+2+rel)); return 2; }
                        rel = (int8_t) RBYTE(addr+1); snprintf(buf, bufLen, "jr %s,%04Xh", cc[y-4], (uint16_t)(addr+2+rel)); return 2;
                    case 1:
                        if (q == 0) { nn = RBYTE(addr+1)|(RBYTE(addr+2)<<8); snprintf(buf, bufLen, "ld %s,%04Xh", rp[p], nn); return 3; }
                        snprintf(buf, bufLen, "add hl,%s", rp[p]); return 1;
                    case 2:
                        if (q == 0)
                        {
                            if (p == 0) { snprintf(buf, bufLen, "ld (bc),a"); return 1; }
                            if (p == 1) { snprintf(buf, bufLen, "ld (de),a"); return 1; }
                            if (p == 2) { nn = RBYTE(addr+1)|(RBYTE(addr+2)<<8); snprintf(buf, bufLen, "ld (%04Xh),hl", nn); return 3; }
                            nn = RBYTE(addr+1)|(RBYTE(addr+2)<<8); snprintf(buf, bufLen, "ld (%04Xh),a", nn); return 3;
                        }
                        else
                        {
                            if (p == 0) { snprintf(buf, bufLen, "ld a,(bc)"); return 1; }
                            if (p == 1) { snprintf(buf, bufLen, "ld a,(de)"); return 1; }
                            if (p == 2) { nn = RBYTE(addr+1)|(RBYTE(addr+2)<<8); snprintf(buf, bufLen, "ld hl,(%04Xh)", nn); return 3; }
                            nn = RBYTE(addr+1)|(RBYTE(addr+2)<<8); snprintf(buf, bufLen, "ld a,(%04Xh)", nn); return 3;
                        }
                    case 3:
                        snprintf(buf, bufLen, "%s %s", q == 0 ? "inc" : "dec", rp[p]); return 1;
                    case 4: snprintf(buf, bufLen, "inc %s", r8[y]); return 1;
                    case 5: snprintf(buf, bufLen, "dec %s", r8[y]); return 1;
                    case 6: snprintf(buf, bufLen, "ld %s,%02Xh", r8[y], RBYTE(addr+1)); return 2;
                    case 7:
                    {
                        static const char *misc07[] = {"rlca","rrca","rla","rra","daa","cpl","scf","ccf"};
                        snprintf(buf, bufLen, "%s", misc07[y]); return 1;
                    }
                }
                break;
            case 1:
                if (op == 0x76) { snprintf(buf, bufLen, "halt"); return 1; }
                snprintf(buf, bufLen, "ld %s,%s", r8[y], r8[z]); return 1;
            case 2:
                snprintf(buf, bufLen, "%s%s", alu[y], r8[z]); return 1;
            case 3:
                switch (z)
                {
                    case 0: snprintf(buf, bufLen, "ret %s", cc[y]); return 1;
                    case 1:
                        if (q == 0) { snprintf(buf, bufLen, "pop %s", rp2[p]); return 1; }
                        if (p == 0) { snprintf(buf, bufLen, "ret"); return 1; }
                        if (p == 1) { snprintf(buf, bufLen, "exx"); return 1; }
                        if (p == 2) { snprintf(buf, bufLen, "jp (hl)"); return 1; }
                        snprintf(buf, bufLen, "ld sp,hl"); return 1;
                    case 2: nn = RBYTE(addr+1)|(RBYTE(addr+2)<<8); snprintf(buf, bufLen, "jp %s,%04Xh", cc[y], nn); return 3;
                    case 3:
                        if (y == 0) { nn = RBYTE(addr+1)|(RBYTE(addr+2)<<8); snprintf(buf, bufLen, "jp %04Xh", nn); return 3; }
                        if (y == 2) { snprintf(buf, bufLen, "out (%02Xh),a", RBYTE(addr+1)); return 2; }
                        if (y == 3) { snprintf(buf, bufLen, "in a,(%02Xh)", RBYTE(addr+1)); return 2; }
                        if (y == 4) { snprintf(buf, bufLen, "ex (sp),hl"); return 1; }
                        if (y == 5) { snprintf(buf, bufLen, "ex de,hl"); return 1; }
                        if (y == 6) { snprintf(buf, bufLen, "di"); return 1; }
                        snprintf(buf, bufLen, "ei"); return 1;
                    case 4: nn = RBYTE(addr+1)|(RBYTE(addr+2)<<8); snprintf(buf, bufLen, "call %s,%04Xh", cc[y], nn); return 3;
                    case 5:
                        if (q == 0) { snprintf(buf, bufLen, "push %s", rp2[p]); return 1; }
                        if (p == 0) { nn = RBYTE(addr+1)|(RBYTE(addr+2)<<8); snprintf(buf, bufLen, "call %04Xh", nn); return 3; }
                        snprintf(buf, bufLen, "?%02X", op); return 1;  // DD/ED/FD handled above
                    case 6: snprintf(buf, bufLen, "%s%02Xh", alu[y], RBYTE(addr+1)); return 2;
                    case 7: snprintf(buf, bufLen, "rst %02Xh", y * 8); return 1;
                }
                break;
        }
    }

    snprintf(buf, bufLen, "?%02X", op);
    return len;
    #undef RBYTE
}

#endif  // TARGET_CPU_Z80

// Wrapper: disassemble one instruction through the active CPU's decoder and uppercase the mnemonic.
// g_disRead selects which memory view the operand bytes come from, so this stays the single entry
// point every command uses.
static int disasmOne(t_CPU *cpu, uint16_t addr, char *buf, int bufLen)
{
    int len = cpuOps->disasmOne(cpu, addr, g_disRead, buf, bufLen);
    for (char *p = buf; *p; p++)
        *p = (char) toupper((unsigned char) *p);
    return len;
}

// ---------------------------------------------------------------------------
// Command: dis — disassemble Z80 memory
//   dis [p|v] [addr] [count]
//   (no flag) = auto — follows Z80 memory map (physical or virtual per block)
//   p = force physical host memory (Z80 bus)
//   v = force virtual PSRAM.  Address bits 23:16 select bank.
// Defaults to current PC if no addr given.
// ---------------------------------------------------------------------------
static void cmdDisDesc(t_CPU *cpu, int argc, char **argv)
{
    (void) cpu;
    if (argc >= 2)
        g_disDesc = (uint8_t) (strcmp(argv[1], "off") != 0 && strcmp(argv[1], "0") != 0);
    else
        g_disDesc = !g_disDesc;
    shPrintf("Mnemonic descriptions: %s\r\n", g_disDesc ? "ON" : "OFF");
}

static void cmdDis(t_CPU *cpu, int argc, char **argv)
{
    if (!cpu || !CPU_PSRAM(cpu)) { shPuts("CPU/PSRAM not initialised.\r\n"); return; }

    // Parse optional memory type: p, v, or auto (default).
    int argIdx = 1;
    char type = 'a';  // 'a' = auto (follow Z80 memory map)
    if (argc >= 2 && (argv[1][0] == 'p' || argv[1][0] == 'v') && strlen(argv[1]) == 1)
    {
        type = argv[1][0];
        argIdx++;
    }

    uint32_t fullAddr = (argIdx < argc) ? parseAddr(argv[argIdx++]) : (uint32_t) cpuOps->getPC(cpu);
    int count = (argIdx < argc) ? (int) strtoul(argv[argIdx], NULL, 0) : 16;
    if (count <= 0) count = 16;

    // Auto-hold the CPU for a consistent snapshot.  Track whether we
    // performed the hold so we don't release a user-initiated hold.
    bool autoHeld = false;
    if (!cpu->hold)
    {
        cpu->hold = true;
        int timeout = 3000;
        while (!cpu->holdAck && timeout > 0) { sleep_ms(1); timeout--; }
        if (cpu->holdAck)
            autoHeld = true;
        else
            cpu->hold = false;  // Timed out — proceed without hold.
    }

    uint16_t addr;
    if (type == 'a')
    {
        // Auto: follow Z80 memory map (physical or virtual per block).
        g_disRead = disReadMapped;
        addr = (uint16_t) fullAddr;
        shPrintf("\r\nDisassembly %04X:\r\n", addr);
    }
    else if (type == 'p')
    {
        g_disRead = disReadPhysical;
        addr = (uint16_t) fullAddr;
        shPrintf("\r\nDisassembly (physical) %04X:\r\n", addr);
    }
    else
    {
        // Virtual: bits 23:16 = bank, bits 15:0 = address.
        g_disBank = (uint8_t)((fullAddr >> 16) & 0xFF);
        addr = (uint16_t)(fullAddr & 0xFFFF);
        if (g_disBank > 0)
        {
            g_disRead = disReadBanked;
            shPrintf("\r\nDisassembly (virtual bank %d) %04X:\r\n", g_disBank, addr);
        }
        else
        {
            g_disRead = disReadVirtual;
            shPrintf("\r\nDisassembly (virtual) %04X:\r\n", addr);
        }
    }

    char mnemBuf[128];
    for (int i = 0; i < count; i++)
    {
        int len = disasmOne(cpu, addr, mnemBuf, sizeof(mnemBuf));
        disAppendDesc(mnemBuf, sizeof(mnemBuf));

        // Print address and raw bytes.
        shPrintf("%04X  ", addr);
        for (int b = 0; b < 4; b++)
        {
            if (b < len)
                shPrintf("%02X ", g_disRead(cpu, (uint16_t)(addr + b)));
            else
                shPuts("   ");
        }
        // Mark current PC with '>'.
        char marker = (type == 'v' && g_disBank == 0 && addr == cpuOps->getPC(cpu)) ? '>' : ' ';
        shPrintf("%c %s\r\n", marker, mnemBuf);

        addr = (uint16_t)(addr + len);

        if ((i & 0x0F) == 0x0F)
            shFlush();
    }

    // Release hold only if we acquired it.
    if (autoHeld)
        cpu->hold = false;

    // Restore default read function.
    g_disRead = disReadVirtual;
    g_disBank = 0;
}

// ---------------------------------------------------------------------------
// Command: wm — write memory
//   wm [p|v|r] <addr> <byte> [byte...]   — write bytes
//   wm [p|v|r] <addr> fill <val> <len>   — fill range with a value
//   wm r <addr> test                      — PSRAM write-read-back test
//   Modes: (none)=auto mapped, p=physical Z80 bus, v=virtual PSRAM bank, r=RP2350 address
// ---------------------------------------------------------------------------
static void cmdWm(t_CPU *cpu, int argc, char **argv)
{
    if (!cpu || !CPU_PSRAM(cpu)) { shPuts("CPU/PSRAM not initialised.\r\n"); return; }

    // Parse optional type override.
    int argIdx = 1;
    char type = 'a';
    if (argc >= 2 && argv[1][1] == '\0')
    {
        char c = (char) tolower((unsigned char) argv[1][0]);
        if (c == 'p') { type = 'p'; argIdx++; }
        else if (c == 'v') { type = 'v'; argIdx++; }
        else if (c == 'r') { type = 'r'; argIdx++; }
    }

    if (argc - argIdx < 2)
    {
        shPuts("Usage: wm [p|v|r] <addr> <byte> [byte...]\r\n");
        shPuts("       wm [p|v|r] <addr> fill <val> <len> [w|d]\r\n");
        shPuts("       wm r <addr> test\r\n");
        shPrintf("  p = physical (bus write)   v = %s banked memory, bank<<16|offset\r\n", cpuOps->name);
        shPuts("  r = raw RP2350 address: PSRAM 0x11000000-0x117FFFFF, SRAM 0x20000000+\r\n");
        return;
    }

    uint32_t fullAddr = parseAddr(argv[argIdx++]);

    // Raw RP2350 address: validate range.
    if (type == 'r')
    {
        if (!(fullAddr >= 0x11000000 && fullAddr <= 0x117FFFFF) &&
            !(fullAddr >= 0x20000000 && fullAddr <= 0x20FFFFFF))
        {
            shPrintf("Address %08lX not in writable region (PSRAM 0x11000000-0x117FFFFF, SRAM 0x20000000+)\r\n",
                     (unsigned long)fullAddr);
            return;
        }

        // Test subcommand: write-read-back with cache invalidation.
        if (argIdx < argc && strcmp(argv[argIdx], "test") == 0)
        {
            volatile uint8_t *p = (volatile uint8_t *)fullAddr;
            xip_cache_invalidate_all();
            __dsb();
            shPrintf("PSRAM test at %08lX:\r\n", (unsigned long)fullAddr);
            shPrintf("  Before:              %02X %02X %02X %02X\r\n", p[0], p[1], p[2], p[3]);
            p[0] = 0xDE; p[1] = 0xAD; p[2] = 0xBE; p[3] = 0xEF;
            shPrintf("  After write (cached): %02X %02X %02X %02X\r\n", p[0], p[1], p[2], p[3]);
            __dsb();
            xip_cache_invalidate_all();
            __dsb();
            shPrintf("  After cache flush:   %02X %02X %02X %02X\r\n", p[0], p[1], p[2], p[3]);
            bool ok = (p[0] == 0xDE && p[1] == 0xAD && p[2] == 0xBE && p[3] == 0xEF);
            shPrintf("  Result: %s\r\n", ok ? "PASS" : "FAIL");
            return;
        }

        // Fill subcommand for raw address.
        if (argIdx < argc && strcmp(argv[argIdx], "fill") == 0)
        {
            argIdx++;
            if (argc - argIdx < 2) { shPuts("Usage: wm r <addr> fill <val> <len>\r\n"); return; }
            uint8_t val = (uint8_t)parseAddr(argv[argIdx++]);
            uint32_t len = parseAddr(argv[argIdx++]);
            memset((void *)fullAddr, val, len);
            __dsb();
            shPrintf("Filled %lu bytes at %08lX with %02X\r\n",
                     (unsigned long)len, (unsigned long)fullAddr, val);
            return;
        }

        // Byte write for raw address.
        int written = 0;
        for (int i = argIdx; i < argc; i++)
        {
            uint8_t val = (uint8_t) strtoul(argv[i], NULL, 16);
            *(volatile uint8_t *)(fullAddr + (uint32_t)written) = val;
            written++;
        }
        __dsb();
        shPrintf("Wrote %d byte(s) at %08lX (RP2350).\r\n", written, (unsigned long)fullAddr);
        return;
    }

    // Z80 modes: auto/physical/virtual.
    uint16_t addr = (uint16_t)(fullAddr & 0xFFFF);

    // Check for fill subcommand.
    if (argIdx < argc && strcmp(argv[argIdx], "fill") == 0)
    {
        argIdx++;
        if (argc - argIdx < 2) { shPuts("Usage: wm [p|v] <addr> fill <val> <len> [w|d]\r\n"); return; }
        uint32_t value = parseAddr(argv[argIdx++]);
        uint32_t len = parseAddr(argv[argIdx++]);
        int width = 1;
        if (argIdx < argc)
        {
            char w = (char)tolower((unsigned char)argv[argIdx][0]);
            if (w == 'w') width = 2;
            else if (w == 'd') width = 4;
        }

        bool autoHeld = false;
        if (!cpu->hold)
        {
            cpu->hold = true;
            int timeout = 3000;
            while (!cpu->holdAck && timeout > 0) { sleep_ms(1); timeout--; }
            if (cpu->holdAck) autoHeld = true; else cpu->hold = false;
        }

        uint32_t ramSize = MEMORY_PAGE_BANKS * MEMORY_PAGE_SIZE;
        uint32_t filled = 0;
        for (uint32_t off = 0; off < len; off += (uint32_t)width)
        {
            for (int b = 0; b < width && (off + (uint32_t)b) < len; b++)
            {
                uint8_t byte = (uint8_t)((value >> (b * 8)) & 0xFF);
                uint16_t wa = (uint16_t)(addr + off + (uint32_t)b);
                if (type == 'p')
                    cpuOps->writePhysicalMem(cpu, wa, byte);
                else if (type == 'v')
                {
                    uint32_t psAddr = (fullAddr & 0x00FF0000) | wa;
                    CPU_PSRAM(cpu)->RAM[psAddr % ramSize] = byte;
                }
                else
                    memWriteMapped(cpu, wa, byte);
                filled++;
            }
        }

        const char *label = (type == 'p') ? "physical" : (type == 'v') ? "virtual" : "mapped";
        // Same trap as the dump: a Z80-space fill of an RP2350-looking address writes a bank, not PSRAM.
        if (type != 'r' && fullAddr >= 0x11000000)
            shPrintf("Note: %08lX is an RP2350 address - this wrote bank %lu offset %04lX of the Z80's "
                     "space. Use 'wm r %08lX ...' for PSRAM itself.\r\n",
                     (unsigned long) fullAddr, (unsigned long) ((fullAddr >> 16) & 0xFF),
                     (unsigned long) (fullAddr & 0xFFFF), (unsigned long) fullAddr);
        shPrintf("Filled %lu byte(s) at %04X with %0*lX (%s).\r\n",
                 (unsigned long)filled, addr, width * 2, (unsigned long)value, label);
        if (autoHeld) cpu->hold = false;
        return;
    }

    // Auto-hold for physical or mapped writes.
    bool autoHeld = false;
    if (!cpu->hold)
    {
        cpu->hold = true;
        int timeout = 3000;
        while (!cpu->holdAck && timeout > 0) { sleep_ms(1); timeout--; }
        if (cpu->holdAck)
            autoHeld = true;
        else
            cpu->hold = false;
    }

    int written = 0;
    for (int i = argIdx; i < argc; i++)
    {
        uint8_t val = (uint8_t) strtoul(argv[i], NULL, 16);
        uint16_t wa = (uint16_t)(addr + written);

        if (type == 'p')
        {
            cpuOps->writePhysicalMem(cpu, wa, val);
        }
        else if (type == 'v')
        {
            uint32_t psAddr = (fullAddr & 0x00FF0000) | wa;
            CPU_PSRAM(cpu)->RAM[psAddr % (MEMORY_PAGE_BANKS * MEMORY_PAGE_SIZE)] = val;
        }
        else
        {
            memWriteMapped(cpu, wa, val);
        }
        written++;
    }

    const char *label = (type == 'p') ? "physical" : (type == 'v') ? "virtual" : "mapped";
    shPrintf("Wrote %d byte(s) at %04X (%s).\r\n", written, addr, label);

    if (autoHeld)
        cpu->hold = false;
}

// ---------------------------------------------------------------------------
// Command: copy — copy between physical host memory and virtual PSRAM
//   copy pv <physAddr> <len> <virtAddr>   — physical → virtual
//   copy vp <virtAddr> <len> <physAddr>   — virtual → physical
//   copy fp <physAddr> <len> <virtAddr>   — physical(fetch) → virtual
//
// Physical addresses are 16-bit Z80 addresses.
// Virtual addresses use bits 23:16 as the PSRAM bank.
// DRAM refresh is performed periodically during physical reads.
// ---------------------------------------------------------------------------
static void cmdCopy(t_CPU *cpu, int argc, char **argv)
{
    if (!cpu || !CPU_PSRAM(cpu)) { shPuts("CPU/PSRAM not initialised.\r\n"); return; }

    if (argc < 5)
    {
        shPuts("Usage: copy <pv|fp|vp> <srcAddr> <len> <dstAddr>\r\n");
        shPuts("  pv = physical(read) → virtual\r\n");
        shPuts("  fp = physical(fetch) → virtual\r\n");
        shPuts("  vp = virtual → physical\r\n");
        shPuts("  Virtual addr: bits 23:16 = bank\r\n");
        return;
    }

    char *dir = argv[1];
    uint32_t srcAddr = parseAddr(argv[2]);
    uint32_t len = parseAddr(argv[3]);
    uint32_t dstAddr = parseAddr(argv[4]);

    if (len == 0) { shPuts("Length must be > 0.\r\n"); return; }

    // Determine direction.
    bool physToVirt = false;
    bool useFetch = false;
    if (strcasecmp(dir, "pv") == 0)      { physToVirt = true; useFetch = false; }
    else if (strcasecmp(dir, "fp") == 0) { physToVirt = true; useFetch = true; }
    else if (strcasecmp(dir, "vp") == 0) { physToVirt = false; }
    else
    {
        shPuts("Direction must be pv, fp, or vp.\r\n");
        return;
    }

    // Auto-hold.
    bool autoHeld = false;
    if (!cpu->hold)
    {
        cpu->hold = true;
        int timeout = 3000;
        while (!cpu->holdAck && timeout > 0) { sleep_ms(1); timeout--; }
        if (cpu->holdAck)
            autoHeld = true;
        else
        {
            cpu->hold = false;
            shPuts("Timeout waiting for CPU hold.\r\n");
            return;
        }
    }

    uint32_t ramSize = MEMORY_PAGE_BANKS * MEMORY_PAGE_SIZE;

    if (physToVirt)
    {
        // Physical → Virtual: read from host bus, write to PSRAM.
        uint16_t pAddr = (uint16_t)(srcAddr & 0xFFFF);
        uint32_t vBase = dstAddr & 0x00FF0000;

        shPrintf("Copy %s %04X → virtual %06lX, %lu bytes...\r\n",
                 useFetch ? "fetch" : "read", pAddr,
                 (unsigned long)(vBase | (pAddr & 0xFFFF)), (unsigned long) len);

        for (uint32_t i = 0; i < len; i++)
        {
            uint16_t pa = (uint16_t)(pAddr + i);
            uint8_t b;
            if (!gpio_get(cpuOps->resetPin))
            {
                shPuts("Aborted — /RESET is LOW.\r\n");
                break;
            }
            b = useFetch ? cpuOps->fetchPhysicalMem(cpu, pa) : cpuOps->readPhysicalMem(cpu, pa);
            uint32_t vAddr = vBase | (uint16_t)(((dstAddr & 0xFFFF) + i));
            CPU_PSRAM(cpu)->RAM[vAddr % ramSize] = b;

            // DRAM refresh for non-fetch reads.
            if (!useFetch && (i & 0x0F) == 0x0F)
                cpuOps->refreshDRAM(cpu);
            if ((i & 0x3FF) == 0)
                watchdog_update();
        }
    }
    else
    {
        // Virtual → Physical: read from PSRAM, write to host bus.
        uint32_t vBase = srcAddr & 0x00FF0000;
        uint16_t pAddr = (uint16_t)(dstAddr & 0xFFFF);

        shPrintf("Copy virtual %06lX → physical %04X, %lu bytes...\r\n",
                 (unsigned long)(vBase | (srcAddr & 0xFFFF)), pAddr, (unsigned long) len);

        for (uint32_t i = 0; i < len; i++)
        {
            uint32_t vAddr = vBase | (uint16_t)(((srcAddr & 0xFFFF) + i));
            uint8_t b = CPU_PSRAM(cpu)->RAM[vAddr % ramSize];
            uint16_t pa = (uint16_t)(pAddr + i);
            if (!gpio_get(cpuOps->resetPin))
            {
                shPuts("Aborted — /RESET is LOW.\r\n");
                break;
            }
            cpuOps->writePhysicalMem(cpu, pa, b);

            if ((i & 0x0F) == 0x0F)
                cpuOps->refreshDRAM(cpu);
            if ((i & 0x3FF) == 0)
                watchdog_update();
        }
    }

    shPuts("Done.\r\n");

    if (autoHeld)
        cpu->hold = false;
}

// ---------------------------------------------------------------------------
// Command: memtest — physical memory write/read test
//   memtest <addr> <len> [pattern]
//
// Writes a pattern to physical memory, reads back via readPhysicalMem
// and fetchPhysicalMem, and compares.  Shows all three columns so you
// can see which path (write, read, fetch) is correct or corrupted.
// Default pattern: ascending bytes (00, 01, 02, ...).
// CPU must be held.
// ---------------------------------------------------------------------------
static void cmdMemtest(t_CPU *cpu, int argc, char **argv)
{
    if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }

    // DECAY MODE:  memtest decay <addr> <len> <pat> <secs>
    // Fill, refresh at normal cadence for <secs>, verify.  Reports each flipped cell with bit# and
    // direction + a per-DATA-BIT histogram - one hot bit column = one physical DRAM chip decaying
    // (PCW RAM = 1-bit-wide devices).  Reproduces the sentinel's finding on demand.
    if (argc >= 2 && strcmp(argv[1], "decay") == 0)
    {
        if (argc < 6) { shPuts("Usage: memtest decay <addr> <len> <pat> <secs>\r\n"); return; }
        if (!ensureHeld(cpu)) return;

        uint32_t addr = parseAddr(argv[2]);
        uint32_t len  = parseAddr(argv[3]);
        uint8_t  pat  = (uint8_t) strtoul(argv[4], NULL, 16);
        uint32_t secs = strtoul(argv[5], NULL, 0);
        if (len == 0 || len > 0x10000) { shPuts("Length must be 1..65536.\r\n"); return; }
        if (secs > 3600) secs = 3600;
        // Clamp to the 16-bit space so the range can't wrap and re-hit low memory.
        if (addr + len > 0x10000) len = 0x10000 - addr;
        // The GA maintains the keyboard matrix at KBD_LO..FFFF; it overwrites whatever we store, so
        // exclude it from fill AND verify or it always shows as "decay".
        #define KBD_LO 0xFFF0
        #define IS_KBD(a) ((a) >= KBD_LO && (a) <= 0xFFFF)

        shPrintf("\r\nDecay test %04lX-%04lX pat=%02X hold=%lus (skips kbd FFF0-FFFF):\r\n",
                 (unsigned long) addr, (unsigned long)(addr + len - 1), pat, (unsigned long) secs);
        for (uint32_t i = 0; i < len; i++)
        {
            uint16_t a = (uint16_t)(addr + i);
            if (IS_KBD(a)) continue;
            cpuOps->writePhysicalMem(cpu, a, pat);
            if ((i & 0x3F) == 0x3F) cpuOps->refreshDRAM(cpu);
            if ((i & 0x3FF) == 0)   watchdog_update();
        }
        shPuts("  filled; holding with refresh...\r\n"); shFlush();

        for (uint32_t ms = 0; ms < secs * 1000UL; ms++)
        {
            cpuOps->refreshDRAM(cpu);
            sleep_ms(1);
            if ((ms & 0xFF) == 0) watchdog_update();
        }

        uint32_t bitHist[8] = {0};
        uint32_t flips = 0;
        for (uint32_t i = 0; i < len; i++)
        {
            uint16_t a = (uint16_t)(addr + i);
            if (IS_KBD(a)) continue;
            uint8_t got = cpuOps->readPhysicalMem(cpu, a);
            if (got != pat)
            {
                uint8_t diff = got ^ pat;
                if (flips < 64)
                    for (int b = 0; b < 8; b++)
                        if (diff & (1u << b))
                            shPrintf("  %04X bit%d %d->%d\r\n", a, b,
                                     (pat >> b) & 1, (got >> b) & 1);
                for (int b = 0; b < 8; b++) if (diff & (1u << b)) bitHist[b]++;
                flips++;
            }
            if ((i & 0x3F) == 0x3F) cpuOps->refreshDRAM(cpu);
            if ((i & 0x3FF) == 0)   watchdog_update();
        }
        #undef KBD_LO
        #undef IS_KBD

        shPrintf("\r\nDecay result: %lu cells flipped / %lu (%lu.%02lu%%)\r\n",
                 (unsigned long) flips, (unsigned long) len,
                 (unsigned long)(flips * 100UL / len), (unsigned long)((flips * 10000UL / len) % 100));
        shPuts("  per-bit flips: ");
        for (int b = 7; b >= 0; b--) shPrintf("D%d=%lu ", b, (unsigned long) bitHist[b]);
        shPuts("\r\n");
        if (flips)
        {
            int hot = 0; for (int b = 1; b < 8; b++) if (bitHist[b] > bitHist[hot]) hot = b;
            uint32_t tot = 0; for (int b = 0; b < 8; b++) tot += bitHist[b];
            if (tot && bitHist[hot] * 100UL / tot >= 80)
                shPrintf("  => %lu%% of flips are D%d: ONE physical DRAM chip decaying.\r\n",
                         (unsigned long)(bitHist[hot] * 100UL / tot), hot);
            else
                shPuts("  => flips spread across bits: row/refresh-starvation, not one chip.\r\n");
        }
        return;
    }

    if (argc < 3)
    {
        shPuts("Usage: memtest <addr> <len> [pattern] [passes]\r\n");
        shPuts("       memtest decay <addr> <len> <pat> <secs>\r\n");
        return;
    }
    if (!ensureHeld(cpu)) return;

    uint32_t addr = parseAddr(argv[1]);
    uint32_t len = parseAddr(argv[2]);
    bool useFixed = (argc >= 4);
    uint8_t fixedPat = useFixed ? (uint8_t) strtoul(argv[3], NULL, 16) : 0;
    int passes = (argc >= 5) ? (int) strtoul(argv[4], NULL, 0) : 1;
    if (passes <= 0) passes = 1;
    if (passes > 10000) passes = 10000;
    if (len == 0 || len > 0x4000)
    {
        shPuts("Length must be 1..16384 (use 'memtest decay' for large ranges).\r\n");
        return;
    }

    #define ANSI_RED "\033[1;31m"
    #define ANSI_YEL "\033[1;33m"
    #define ANSI_GRN "\033[1;32m"
    #define ANSI_RST "\033[0m"

    uint16_t *errCnt = (uint16_t *) calloc(len * 4, sizeof(uint16_t));
    if (!errCnt) { shPuts("malloc failed.\r\n"); return; }
    uint8_t *readBuf = (uint8_t *) malloc(len);
    uint8_t *fetchBuf = (uint8_t *) malloc(len);
    if (!readBuf || !fetchBuf) { free(errCnt); free(readBuf); free(fetchBuf); shPuts("malloc failed.\r\n"); return; }

    int totalBulkR = 0, totalBulkF = 0, totalIntR = 0, totalIntF = 0;
    uint32_t bitHist[8] = {0};

    shPrintf("\r\nMemtest %04lX-%04lX, %d pass%s:\r\n", (unsigned long) addr,
             (unsigned long)(addr + len - 1), passes, passes > 1 ? "es" : "");

    for (int pass = 0; pass < passes; pass++)
    {
        watchdog_update();
        if (passes > 1 && (pass % 10 == 0)) shPrintf("  pass %d/%d...\r\n", pass + 1, passes);

        for (uint32_t i = 0; i < len; i++)
        {
            uint8_t pat = useFixed ? fixedPat : (uint8_t)(i & 0xFF);
            cpuOps->writePhysicalMem(cpu, (uint16_t)(addr + i), pat);
            if ((i & 0x0F) == 0x0F) cpuOps->refreshDRAM(cpu);
            if ((i & 0x3FF) == 0)   watchdog_update();
        }
        watchdog_update();
        for (uint32_t i = 0; i < len; i++)
        {
            readBuf[i] = cpuOps->readPhysicalMem(cpu, (uint16_t)(addr + i));
            if ((i & 0x0F) == 0x0F) cpuOps->refreshDRAM(cpu);
            if ((i & 0x3FF) == 0)   watchdog_update();
        }
        for (uint32_t i = 0; i < len; i++)
        {
            uint8_t pat = useFixed ? fixedPat : (uint8_t)(i & 0xFF);
            cpuOps->writePhysicalMem(cpu, (uint16_t)(addr + i), pat);
            if ((i & 0x0F) == 0x0F) cpuOps->refreshDRAM(cpu);
            if ((i & 0x3FF) == 0)   watchdog_update();
        }
        watchdog_update();
        for (uint32_t i = 0; i < len; i++)
        {
            fetchBuf[i] = cpuOps->fetchPhysicalMem(cpu, (uint16_t)(addr + i));
            if ((i & 0x3FF) == 0) watchdog_update();
        }
        for (uint32_t i = 0; i < len; i++)
        {
            uint8_t pat = useFixed ? fixedPat : (uint8_t)(i & 0xFF);
            if (readBuf[i] != pat)  { errCnt[i * 4 + 0]++; totalBulkR++;
                                      for (int b=0;b<8;b++) if ((readBuf[i]^pat)&(1u<<b)) bitHist[b]++; }
            if (fetchBuf[i] != pat) { errCnt[i * 4 + 1]++; totalBulkF++; }
        }
        for (uint32_t i = 0; i < len; i++)
        {
            uint8_t pat = useFixed ? fixedPat : (uint8_t)(i & 0xFF);
            cpuOps->writePhysicalMem(cpu, (uint16_t)(addr + i), pat);
            uint8_t gotR = cpuOps->readPhysicalMem(cpu, (uint16_t)(addr + i));
            uint8_t gotF = cpuOps->fetchPhysicalMem(cpu, (uint16_t)(addr + i));
            if (gotR != pat) { errCnt[i * 4 + 2]++; totalIntR++; }
            if (gotF != pat) { errCnt[i * 4 + 3]++; totalIntF++; }
            if ((i & 0x3FF) == 0) watchdog_update();
        }
    }

    shPrintf("\r\n=== Results after %d pass%s ===\r\n", passes, passes > 1 ? "es" : "");
    shPuts("Addr   BulkRd  BulkFt  IntRd   IntFt\r\n");
    int addrsWithErrors = 0;
    for (uint32_t i = 0; i < len; i++)
    {
        uint16_t bR = errCnt[i * 4 + 0], bF = errCnt[i * 4 + 1];
        uint16_t iR = errCnt[i * 4 + 2], iF = errCnt[i * 4 + 3];
        if (bR || bF || iR || iF)
        {
            addrsWithErrors++;
            shPrintf("%04lX   ", (unsigned long)(addr + i));
            if (bR) shPrintf(ANSI_RED "%5d" ANSI_RST "   ", bR); else shPuts("    0   ");
            if (bF) shPrintf(ANSI_YEL "%5d" ANSI_RST "   ", bF); else shPuts("    0   ");
            if (iR) shPrintf(ANSI_RED "%5d" ANSI_RST "   ", iR); else shPuts("    0   ");
            if (iF) shPrintf(ANSI_YEL "%5d" ANSI_RST "\r\n", iF); else shPuts("    0\r\n");
            if ((addrsWithErrors & 0x1F) == 0) shFlush();
        }
    }
    if (addrsWithErrors == 0) shPuts(ANSI_GRN "No errors." ANSI_RST "\r\n");
    shPrintf("\r\nTotals (%d passes x %lu bytes = %lu ops):\r\n",
             passes, (unsigned long) len, (unsigned long)(passes * len));
    shPrintf("  Bulk:        read=%d  fetch=%d\r\n", totalBulkR, totalBulkF);
    shPrintf("  Interleaved: read=%d  fetch=%d\r\n", totalIntR, totalIntF);
    shPrintf("  Addresses with errors: %d / %lu\r\n", addrsWithErrors, (unsigned long) len);
    if (totalBulkR)
    {
        shPuts("  bulk-read per-bit: ");
        for (int b = 7; b >= 0; b--) shPrintf("D%d=%lu ", b, (unsigned long) bitHist[b]);
        shPuts("\r\n");
    }
    free(errCnt); free(readBuf); free(fetchBuf);
    #undef ANSI_RED
    #undef ANSI_YEL
    #undef ANSI_GRN
    #undef ANSI_RST
}
// ---------------------------------------------------------------------------
// Command: in — read Z80 I/O port
//   in <port>
// CPU must be held.
// ---------------------------------------------------------------------------
static void cmdIn(t_CPU *cpu, int argc, char **argv)
{
    if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }
    if (argc < 2) { shPuts("Usage: in <port>\r\n"); return; }
    if (!ensureHeld(cpu)) return;

    uint16_t port = (uint16_t) parseAddr(argv[1]);
    uint8_t val = cpuOps->readPhysicalIO(cpu, port);
    shPrintf("IN %04X = %02X\r\n", port, val);
}

// ---------------------------------------------------------------------------
// Command: out — write Z80 I/O port
//   out <port> <byte>
// CPU must be held.
// ---------------------------------------------------------------------------
static void cmdOut(t_CPU *cpu, int argc, char **argv)
{
    if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }
    if (argc < 3) { shPuts("Usage: out <port> <byte>\r\n"); return; }
    if (!ensureHeld(cpu)) return;

    uint16_t port = (uint16_t) parseAddr(argv[1]);
    uint8_t val = (uint8_t) strtoul(argv[2], NULL, 16);
    cpuOps->writePhysicalIO(cpu, port, val);
    shPrintf("OUT %04X, %02X\r\n", port, val);
}

// ---------------------------------------------------------------------------
// Command: trace — instruction trace
//   trace on       — enable trace recording
//   trace off      — disable trace recording
//   trace dump [n] — dump last N trace entries (default 32)
//   trace clear    — reset trace buffer
//   trace regs     — toggle register display on rt/byte output
// ---------------------------------------------------------------------------
static bool g_traceShowRegs = false;
static void cmdTrace(t_CPU *cpu, int argc, char **argv)
{
    if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }

    if (argc < 2)
    {
        shPrintf("Trace is %s (%lu entries recorded).\r\n",
                 cpu->dbgTraceEnabled ? "on" : "off", (unsigned long) cpu->dbgTraceCount);
        shPuts("Usage: trace <on|off|dump [n]|clear>\r\n");
        return;
    }

    if (strcmp(argv[1], "on") == 0)
    {
        cpu->dbgTraceEnabled = true;
        shPuts("Trace enabled.\r\n");
    }
    else if (strcmp(argv[1], "off") == 0)
    {
        cpu->dbgTraceEnabled = false;
        shPuts("Trace disabled.\r\n");
    }
    else if (strcmp(argv[1], "regs") == 0)
    {
        g_traceShowRegs = !g_traceShowRegs;
        shPrintf("Trace register display %s.\r\n", g_traceShowRegs ? "ON" : "OFF");
    }
    else if (strcmp(argv[1], "clear") == 0)
    {
        cpu->dbgTraceEnabled = false;
        cpu->dbgTraceHead = 0;
        cpu->dbgTraceCount = 0;
        shPuts("Trace buffer cleared.\r\n");
    }
    else if (strcmp(argv[1], "dump") == 0)
    {
        int n = (argc >= 3) ? (int) strtoul(argv[2], NULL, 0) : 32;
        if (n <= 0) n = 32;

        uint32_t total = cpu->dbgTraceCount;
        uint32_t avail = (total < DBG_TRACE_SZ) ? total : DBG_TRACE_SZ;
        if ((uint32_t) n > avail) n = (int) avail;
        if (n == 0)
        {
            shPuts("Trace buffer empty.\r\n");
            return;
        }

        // Start index: n entries before head.
        uint32_t start = (cpu->dbgTraceHead - (uint32_t) n + DBG_TRACE_SZ) % DBG_TRACE_SZ;

        // Auto-hold for consistent memory reads (physical memory needs hold).
        bool autoHeld = false;
        if (!cpu->hold)
        {
            cpu->hold = true;
            int timeout = 3000;
            while (!cpu->holdAck && timeout > 0) { sleep_ms(1); timeout--; }
            if (cpu->holdAck)
                autoHeld = true;
            else
                cpu->hold = false;
        }

        // Use the Z80 memory map for disassembly so physical memory is read correctly.
        g_disRead = disReadMapped;

        shPrintf("\r\nTrace (last %d of %lu entries):\r\n", n, (unsigned long) total);
        shPuts("  PC   Op  Flags\r\n");

        char mnemBuf[128];
        for (int i = 0; i < n; i++)
        {
            uint32_t entry = cpu->dbgTrace[(start + i) % DBG_TRACE_SZ];
            uint16_t pc = (uint16_t)(entry >> 16);
            uint8_t  op = (uint8_t)((entry >> 8) & 0xFF);
            uint8_t  f  = (uint8_t)(entry & 0xFF);

            if (CPU_PSRAM(cpu))
                disasmOne(cpu, pc, mnemBuf, sizeof(mnemBuf));
            else
                snprintf(mnemBuf, sizeof(mnemBuf), "%02X", op);

            char flagBuf[9];
            formatFlags(f, flagBuf);
            shPrintf("  %04X %02X  %s  %s\r\n", pc, op, flagBuf, mnemBuf);

            if ((i & 0x0F) == 0x0F)
                shFlush();
        }

        g_disRead = disReadVirtual;
        if (autoHeld)
            cpu->hold = false;
    }
    else if (strcmp(argv[1], "rt") == 0 || strcmp(argv[1], "byte") == 0)
    {
        // Real-time trace: execute instructions one at a time, output when PC
        // is within the given address range.  Press any key to stop.
        //   trace rt <startAddr> <endAddr> [delay_ms]    — disassembly output
        //   trace byte <startAddr> <endAddr> [delay_ms]  — raw byte output
        bool disMode = (strcmp(argv[1], "rt") == 0);

        if (argc < 4)
        {
            shPrintf("Usage: trace %s <startAddr> <endAddr> [delay_ms]\r\n", argv[1]);
            return;
        }

        uint16_t rtStart = (uint16_t) parseAddr(argv[2]);
        uint16_t rtEnd = (uint16_t) parseAddr(argv[3]);
        int delayMs = (argc >= 5) ? (int) strtoul(argv[4], NULL, 0) : 0;
        if (rtEnd < rtStart) { uint16_t t = rtStart; rtStart = rtEnd; rtEnd = t; }

        // Ensure CPU is held before starting.
        if (!cpu->hold)
        {
            cpu->hold = true;
            int timeout = 3000;
            while (!cpu->holdAck && timeout > 0) { sleep_ms(1); timeout--; }
            if (!cpu->holdAck) { cpu->hold = false; shPuts("CPU hold timeout.\r\n"); return; }
        }

        shPrintf("\r\nReal-time %s trace %04X-%04X (delay=%dms). Press any key to stop.\r\n",
                 disMode ? "disassembly" : "byte", rtStart, rtEnd, delayMs);

        char mnemBuf[128];
        uint32_t instrCount = 0, shownCount = 0;

        while (1)
        {
            // Keep watchdog and USB alive every iteration.
            watchdog_update();
            tud_task();
            pollUSBtoUART();

            // Check for keypress to stop.
            if (tud_cdc_n_available(DBGSH_CHANNEL))
            {
                uint8_t discard[64];
                tud_cdc_n_read(DBGSH_CHANNEL, discard, sizeof(discard));
                break;
            }

            // Record PC and a register snapshot before execution. The snapshot text is built by
            // the active CPU, so this shows Z80 pairs or 6502 registers without the trace loop
            // knowing which it is.
            uint16_t pc = cpuOps->getPC(cpu);
            char preRegs[64];
            cpuOps->regsOneLine(cpu, preRegs, sizeof(preRegs));

            // Execute one instruction.
            cpu->dbgStepCount = 1;
            cpu->holdAck = false;  // Clear before release — prevents stale true from exiting wait early.
            __dmb();
            cpu->hold = false;

            // Wait for Core 1 to finish.
            int timeout = 3000;
            while (!cpu->holdAck && timeout > 0)
            {
                sleep_ms(1);
                timeout--;
                if ((timeout % 500) == 0)
                {
                    watchdog_update();
                    tud_task();
                }
            }
            if (timeout <= 0)
            {
                shPrintf("Step timeout at PC=%04X.\r\n", cpuOps->getPC(cpu));
                cpu->hold = true;
                // Restart PIO SMs to recover from stuck state so subsequent
                // commands can use the PIO again.
                pioRecoverFromStuck();
                break;
            }

            instrCount++;
            __dsb();

            // Snapshot the captured bytes and bus address IMMEDIATELY after holdAck.
            uint8_t localBytes[4];
            uint8_t localLen = g_dbgInstrLen;
            uint16_t busAddr = g_dbgBusFetchAddr;
            localBytes[0] = g_dbgInstrBytes[0];
            localBytes[1] = g_dbgInstrBytes[1];
            localBytes[2] = g_dbgInstrBytes[2];
            localBytes[3] = g_dbgInstrBytes[3];

            // Output if PC was within the address range.
            if (pc >= rtStart && pc <= rtEnd)
            {
                shownCount++;

                // Copy snapshot to the disassembler's private buffer.
                // This is completely separate from g_dbgInstrBytes (which Core 1 writes to).
                g_disCaptureBytes[0] = localBytes[0];
                g_disCaptureBytes[1] = localBytes[1];
                g_disCaptureBytes[2] = localBytes[2];
                g_disCaptureBytes[3] = localBytes[3];
                g_disCaptureLen = localLen;
                g_disCapturePC = pc;
                g_disRead = disReadCapture;
                int disLen = disasmOne(cpu, pc, mnemBuf, sizeof(mnemBuf));
                int iLen = localLen;
                if (iLen > disLen) iLen = disLen;
                if (iLen > 4) iLen = 4;

                if (disMode)
                {
                    shPrintf("%04X  ", pc);
                    for (int b = 0; b < iLen; b++)
                        shPrintf("%02X ", localBytes[b]);
                    for (int b = iLen; b < 4; b++)
                        shPuts("   ");
                    shPrintf(" %-16s", mnemBuf);
                    if (g_traceShowRegs)
                    {
                        shPuts(preRegs);
                    }
                    if (busAddr != pc)
                        shPrintf(" [bus=%04X]", busAddr);
                    shPuts("\r\n");
                }
                else
                {
                    shPrintf("%04X", pc);
                    for (int b = 0; b < iLen; b++)
                        shPrintf(" %02X", localBytes[b]);
                    if (g_traceShowRegs)
                    {
                        shPuts(" ");
                        shPuts(preRegs);
                    }
                    if (busAddr != pc)
                        shPrintf(" [bus=%04X]", busAddr);
                    shPuts("\r\n");
                }

                // Delay between displayed instructions.
                if (delayMs > 0)
                {
                    for (int d = 0; d < delayMs; d++)
                    {
                        sleep_ms(1);
                        if ((d % 100) == 0) watchdog_update();
                        // Check for early stop during delay.
                        if (tud_cdc_n_available(DBGSH_CHANNEL))
                        {
                            uint8_t discard[64];
                            tud_cdc_n_read(DBGSH_CHANNEL, discard, sizeof(discard));
                            goto rt_done;
                        }
                    }
                }

                if ((shownCount & 0x0F) == 0)
                    shFlush();
            }
        }
rt_done:
        shPrintf("\r\nStopped. %lu instructions executed, %lu displayed.\r\n"
                 "CPU is held — use 'go' to resume or 'step' to single-step.\r\n",
                 (unsigned long) instrCount, (unsigned long) shownCount);
    }
    else
    {
        shPuts("Usage: trace <on|off|dump [n]|clear|rt|byte>\r\n");
    }
}

// ---------------------------------------------------------------------------
// Command: verify — toggle full fetch verification
//   verify on    — verify EVERY fetch against readPhysicalMem (halves speed)
//   verify off   — only check 0x00/0xFF opcodes (default)
// Requires trace to be enabled.
// ---------------------------------------------------------------------------
static void cmdVerify(t_CPU *cpu, int argc, char **argv)
{
    if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }

    if (argc >= 2)
    {
        if (strcmp(argv[1], "on") == 0)
        {
            cpu->dbgVerifyEnabled = true;
            shPuts("Full fetch verification ON (trace must be enabled).\r\n");
        }
        else if (strcmp(argv[1], "off") == 0)
        {
            cpu->dbgVerifyEnabled = false;
            shPuts("Full fetch verification OFF (0x00/0xFF only).\r\n");
        }
        else
            shPuts("Usage: verify <on|off>\r\n");
    }
    else
    {
        shPrintf("Verify is %s.\r\n", cpu->dbgVerifyEnabled ? "ON (all opcodes)" : "OFF (0x00/0xFF only)");
    }
}

// ---------------------------------------------------------------------------
// Command: fwait — force extra wait states in M1 fetch for diagnostic testing
//   fwait <n>      — force n extra T-states (0 = off, 1-4 = extra waits)
//   fwait          — show current setting
// ---------------------------------------------------------------------------
// Forced M1 wait states have no 6502 counterpart - see hasM1Cycle in the ops table.
#ifdef TARGET_CPU_Z80
static void cmdFwait(t_CPU *cpu, int argc, char **argv)
{
    (void) cpu;
    if (argc >= 2)
    {
        int n = (int) strtoul(argv[1], NULL, 0);
        if (n < 0 || n > 4)
        {
            shPuts("Range: 0-4 (0=off).\r\n");
            return;
        }
        g_dbgForceM1Wait = (uint8_t) n;
        if (n == 0)
            shPuts("Forced M1 wait states OFF.\r\n");
        else
            shPrintf("Forcing %d extra M1 wait state%s.\r\n", n, n > 1 ? "s" : "");
    }
    else
    {
        shPrintf("M1 forced wait: %d extra T-state%s.\r\n",
                 g_dbgForceM1Wait, g_dbgForceM1Wait != 1 ? "s" : "");
    }
}
#endif  // TARGET_CPU_Z80

// ---------------------------------------------------------------------------
// Command: iowait — force extra wait states in IO read/write cycles
//   iowait <n>     — force n extra T-states (0 = off, 1-8 = extra waits)
//   iowait         — show current setting
// ---------------------------------------------------------------------------
// Forced I/O wait states have no 6502 counterpart - there is no I/O cycle to stretch.
#ifdef TARGET_CPU_Z80
static void cmdIOwait(t_CPU *cpu, int argc, char **argv)
{
    (void) cpu;
    if (argc >= 2)
    {
        int n = (int) strtoul(argv[1], NULL, 0);
        if (n < 0 || n > 8)
        {
            shPuts("Range: 0-8 (0=off).\r\n");
            return;
        }
        g_dbgForceIOWait = (uint8_t) n;
        if (n == 0)
            shPuts("Forced IO wait states OFF.\r\n");
        else
            shPrintf("Forcing %d extra IO wait state%s.\r\n", n, n > 1 ? "s" : "");
    }
    else
    {
        shPrintf("IO forced wait: %d extra T-state%s.\r\n",
                 g_dbgForceIOWait, g_dbgForceIOWait != 1 ? "s" : "");
    }
}
#endif  // TARGET_CPU_Z80

// ---------------------------------------------------------------------------
// Command: corrupt — show fetch corruption log
//   corrupt         — show log and count
//   corrupt clear   — reset log
// Corruption is detected when trace is enabled and a fetched opcode differs
// from a re-read via readPhysicalMem.  With 'verify on', all opcodes are
// checked.  With 'verify off' (default), only 0x00/0xFF are checked.
// ---------------------------------------------------------------------------
static void cmdCorrupt(t_CPU *cpu, int argc, char **argv)
{
    if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }

    if (argc >= 2 && strcmp(argv[1], "clear") == 0)
    {
        cpu->dbgCorruptCount = 0;
        cpu->dbgCorruptHead = 0;
        shPuts("Corruption log cleared.\r\n");
        return;
    }

    shPrintf("\r\nFetch corruptions detected: %lu (verify=%s)\r\n",
             (unsigned long) cpu->dbgCorruptCount,
             cpu->dbgVerifyEnabled ? "all" : "0x00/0xFF");
    if (cpu->dbgCorruptCount == 0)
    {
        shPuts("(none — enable trace to detect)\r\n");
        return;
    }

    uint32_t avail = (cpu->dbgCorruptCount < DBG_CORRUPT_SZ) ? cpu->dbgCorruptCount : DBG_CORRUPT_SZ;
    uint32_t start = (cpu->dbgCorruptHead - avail + DBG_CORRUPT_SZ) % DBG_CORRUPT_SZ;

    shPuts("  PC    Fetched  Verified\r\n");
    for (uint32_t i = 0; i < avail; i++)
    {
        uint32_t entry = cpu->dbgCorrupt[(start + i) % DBG_CORRUPT_SZ];
        uint16_t pc = (uint16_t)(entry >> 16);
        uint8_t  fetched = (uint8_t)((entry >> 8) & 0xFF);
        uint8_t  verified = (uint8_t)(entry & 0xFF);
        shPrintf("  %04X    %02X        %02X\r\n", pc, fetched, verified);

        if ((i & 0x1F) == 0x1F)
            shFlush();
    }
}

// ---------------------------------------------------------------------------
// Command: piodbg — RP2350 PIO diagnostic display
//   piodbg          — show FDEBUG, FSTAT, FLEVEL, SM PCs, GPIO OE/state
//   piodbg clear    — clear FDEBUG sticky flags
//   piodbg snap     — snapshot FDEBUG, clear, run one fetch, show delta
// ---------------------------------------------------------------------------
static const char *s_pioSmNames[3][4] = {
    { "addr",    "data",   "SM2",      "SM3"    },   // PIO0
    { "cycle",   "busrq",  "SM2",      "SM3"    },   // PIO1
    { "nmi",     "wait",   "sync",     "reset"  },   // PIO2
};

static void pioPrintFdebug(pio_hw_t *pio, int pioIdx)
{
    uint32_t fd = pio->fdebug;
    shPrintf("  FDEBUG=%08lX", (unsigned long) fd);
    if (fd == 0)
    {
        shPuts("  (clean)\r\n");
        return;
    }
    shPuts("  ");
    for (int sm = 0; sm < 4; sm++)
    {
        uint32_t flags = 0;
        if (fd & (1u << (24 + sm))) flags |= 1;  // TXSTALL
        if (fd & (1u << (16 + sm))) flags |= 2;  // TXOVER
        if (fd & (1u << (8 + sm)))  flags |= 4;  // RXUNDER
        if (fd & (1u << (0 + sm)))  flags |= 8;  // RXSTALL
        if (flags)
        {
            shPrintf("%s:", s_pioSmNames[pioIdx][sm]);
            if (flags & 1) shPuts("TxStall ");
            if (flags & 2) shPuts("TxOver ");
            if (flags & 4) shPuts("RxUnder ");
            if (flags & 8) shPuts("RxStall ");
        }
    }
    shPuts("\r\n");
}

static void pioPrintSmState(pio_hw_t *pio, int pioIdx, int sm, uint progOffset)
{
    uint32_t pc   = pio->sm[sm].addr;
    uint32_t instr = pio->sm[sm].instr;
    uint32_t fl   = pio->flevel;
    uint32_t txLvl = (fl >> (sm * 8)) & 0x0F;
    uint32_t rxLvl = (fl >> (sm * 8 + 4)) & 0x0F;
    uint32_t fst  = pio->fstat;
    bool txEmpty = (fst >> (PIO_FSTAT_TXEMPTY_LSB + sm)) & 1;
    bool txFull  = (fst >> (PIO_FSTAT_TXFULL_LSB + sm)) & 1;
    bool rxEmpty = (fst >> (PIO_FSTAT_RXEMPTY_LSB + sm)) & 1;
    bool rxFull  = (fst >> (PIO_FSTAT_RXFULL_LSB + sm)) & 1;

    shPrintf("  SM%d %-6s  PC=%2lu (off+%ld)  instr=%04lX  TX=%lu%s%s  RX=%lu%s%s\r\n",
             sm, s_pioSmNames[pioIdx][sm],
             (unsigned long) pc, (long)(pc - progOffset),
             (unsigned long)(instr & 0xFFFF),
             (unsigned long) txLvl,
             txEmpty ? " E" : "", txFull ? " F" : "",
             (unsigned long) rxLvl,
             rxEmpty ? " E" : "", rxFull ? " F" : "");
}

// RP2350 PIO diagnostics name the Z80 state machines and program offsets.
#ifdef TARGET_CPU_Z80
static void cmdPiodbg(t_CPU *cpu, int argc, char **argv)
{
    (void) cpu;
    pio_hw_t *pios[3] = { pio0_hw, pio1_hw, pio2_hw };
    uint progOffsets[3][4] = {
        { offset_addr, offset_data, 0, 0 },
        { offsetCycle, offset_busrq, 0, 0 },
        { offset_nmi, offset_wait, offset_sync, offset_reset },
    };

    if (argc >= 2 && strcmp(argv[1], "clear") == 0)
    {
        for (int p = 0; p < 3; p++)
            pios[p]->fdebug = 0x0F0F0F0F;  // Write 1 to clear all sticky bits.
        shPuts("FDEBUG cleared on all PIOs.\r\n");
        return;
    }

    // GPIO output enable and pin state for the Z80 bus.
    // GPIO 0-31 in gpio_oe/gpio_in, GPIO 32+ in gpio_hi_oe/gpio_hi_in.
    uint32_t oe    = sio_hw->gpio_oe;
    uint32_t pin   = sio_hw->gpio_in;
    uint32_t pinHi = sio_hw->gpio_hi_in;
    shPuts("\r\n--- RP2350 PIO Diagnostics ---\r\n\r\n");

    shPuts("GPIO State:\r\n");
    uint8_t dataOE = (oe >> 16) & 0xFF;
    shPrintf("  D[7:0] OE=%02X (%s)  val=%02X\r\n",
             dataOE, dataOE == 0xFF ? "OUT" : dataOE == 0x00 ? "IN" : "MIXED",
             (uint8_t)((pin >> 16) & 0xFF));
    shPrintf("  A[15:0] OE=%04X  /RD=%d /WR=%d /BUSACK=%d /HALT=%d\r\n",
             (uint16_t)(oe & 0xFFFF),
             (pin >> 24) & 1, (pin >> 25) & 1,
             (pin >> 26) & 1, (pin >> 27) & 1);
    shPrintf("  /M1=%d /RFSH=%d /MREQ=%d /IORQ=%d\r\n",
             (pin >> 28) & 1, (pin >> 29) & 1,
             (pin >> 30) & 1, (pin >> 31) & 1);
    shPrintf("  /BUSRQ=%d /INT=%d /WAIT=%d CLK=%d /NMI=%d /RESET=%d\r\n",
             (pinHi >> 0) & 1, (pinHi >> 1) & 1,
             (pinHi >> 2) & 1, (pinHi >> 3) & 1,
             (pinHi >> 4) & 1, (pinHi >> 6) & 1);

    // Per-PIO block status.
    for (int p = 0; p < 3; p++)
    {
        shPrintf("\r\nPIO%d:\r\n", p);
        pioPrintFdebug(pios[p], p);
        shPrintf("  IRQ=%02X  FSTAT=%08lX\r\n",
                 pios[p]->irq & 0xFF, (unsigned long) pios[p]->fstat);

        int smCount = (p == 0) ? 2 : (p == 1) ? 2 : 4;
        for (int sm = 0; sm < smCount; sm++)
            pioPrintSmState(pios[p], p, sm, progOffsets[p][sm]);
    }

    shPuts("\r\n");
}
#endif  // TARGET_CPU_Z80

// ===========================================================================
// Z80 Inline Assembler
// ===========================================================================

// Parse a register name, return register index (0-7) or -1.
// b=0 c=1 d=2 e=3 h=4 l=5 (hl)=6 a=7
#ifdef TARGET_CPU_Z80
// ---- Z80 assembler, reached through cpuOps->asmOneLine ----------------------------------
static int asmReg8(const char *s)
{
    if (!s) return -1;
    if (s[0] == '(' && tolower(s[1]) == 'h' && tolower(s[2]) == 'l' && s[3] == ')') return 6;
    if (s[1] == '\0' || s[1] == ',' || s[1] == ')' || s[1] == '+' || s[1] == '-')
    {
        switch (tolower(s[0]))
        {
            case 'b': return 0; case 'c': return 1; case 'd': return 2; case 'e': return 3;
            case 'h': return 4; case 'l': return 5; case 'a': return 7;
        }
    }
    return -1;
}

// Parse a register pair name, return index (0-3) or -1.
// bc=0 de=1 hl=2 sp=3
static int asmRp(const char *s)
{
    if (!s || s[1] == '\0') return -1;
    char c0 = tolower(s[0]), c1 = tolower(s[1]);
    if (c0 == 'b' && c1 == 'c') return 0;
    if (c0 == 'd' && c1 == 'e') return 1;
    if (c0 == 'h' && c1 == 'l') return 2;
    if (c0 == 's' && c1 == 'p') return 3;
    return -1;
}

// Parse push/pop register pair: bc=0 de=1 hl=2 af=3
static int asmRp2(const char *s)
{
    if (!s || s[1] == '\0') return -1;
    char c0 = tolower(s[0]), c1 = tolower(s[1]);
    if (c0 == 'b' && c1 == 'c') return 0;
    if (c0 == 'd' && c1 == 'e') return 1;
    if (c0 == 'h' && c1 == 'l') return 2;
    if (c0 == 'a' && c1 == 'f') return 3;
    return -1;
}

// Parse condition code: nz=0 z=1 nc=2 c=3 po=4 pe=5 p=6 m=7
static int asmCC(const char *s)
{
    if (!s) return -1;
    char c0 = tolower(s[0]);
    if (c0 == 'n' && tolower(s[1]) == 'z') return 0;
    if (c0 == 'z' && (s[1] == '\0' || s[1] == ',')) return 1;
    if (c0 == 'n' && tolower(s[1]) == 'c') return 2;
    if (c0 == 'c' && (s[1] == '\0' || s[1] == ',')) return 3;
    if (c0 == 'p' && tolower(s[1]) == 'o') return 4;
    if (c0 == 'p' && tolower(s[1]) == 'e') return 5;
    if (c0 == 'p' && (s[1] == '\0' || s[1] == ',')) return 6;
    if (c0 == 'm' && (s[1] == '\0' || s[1] == ',')) return 7;
    return -1;
}

// Parse a numeric value (hex with trailing 'h' or '0x' prefix, or decimal).
static bool asmParseNum(const char *s, uint16_t *val)
{
    if (!s || !*s) return false;
    char *end;
    unsigned long v;

    // Trailing 'h' hex: strip it and parse as hex.
    int len = (int) strlen(s);
    if (len > 1 && tolower(s[len - 1]) == 'h')
    {
        char tmp[16];
        if (len - 1 >= (int) sizeof(tmp)) return false;
        memcpy(tmp, s, len - 1);
        tmp[len - 1] = '\0';
        v = strtoul(tmp, &end, 16);
        if (*end != '\0') return false;
        *val = (uint16_t) v;
        return true;
    }

    // 0x prefix or plain decimal/hex via strtoul auto-detect.
    v = strtoul(s, &end, 0);
    if (*end != '\0') return false;
    *val = (uint16_t) v;
    return true;
}

// Check if string matches case-insensitively.
static bool asmMatch(const char *input, const char *pattern)
{
    while (*pattern)
    {
        if (tolower((unsigned char)*input) != tolower((unsigned char)*pattern))
            return false;
        input++; pattern++;
    }
    return true;
}

// Check for "(ix+d)" or "(iy+d)".  Returns 0xDD for IX, 0xFD for IY, 0 if no match.
// Writes displacement into *disp.
static uint8_t asmParseIndexed(const char *s, int8_t *disp)
{
    if (s[0] != '(') return 0;
    char c1 = tolower(s[1]), c2 = tolower(s[2]);
    uint8_t prefix = 0;
    if (c1 == 'i' && c2 == 'x') prefix = 0xDD;
    else if (c1 == 'i' && c2 == 'y') prefix = 0xFD;
    else return 0;

    // Parse displacement: +n, -n, or just ')'.
    const char *p = s + 3;
    if (*p == ')') { *disp = 0; return prefix; }
    if (*p != '+' && *p != '-') return 0;

    // Find closing ')'.
    char tmp[8];
    int ti = 0;
    while (*p && *p != ')' && ti < 7) tmp[ti++] = *p++;
    tmp[ti] = '\0';
    if (*p != ')') return 0;
    *disp = (int8_t) strtol(tmp, NULL, 0);
    return prefix;
}

// Assemble one Z80 mnemonic line.  Writes bytes to out[].  Returns byte count, or -1 on error.
// This handles the full Z80 instruction set.
static int z80AsmOneLine(const char *line, uint8_t *out, uint16_t curAddr)
{
    char buf[DBGSH_LINE_MAX];
    strncpy(buf, line, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';

    // Lowercase the mnemonic part.
    for (char *p = buf; *p; p++) *p = (char) tolower((unsigned char) *p);

    // Remove commas — replace with spaces for tokenizing.
    for (char *p = buf; *p; p++) { if (*p == ',') *p = ' '; }

    // Tokenize.
    char *tok[8];
    int ntok = 0;
    char *p = buf;
    while (*p && ntok < 8)
    {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        tok[ntok++] = p;
        // For parenthesized tokens like (hl) or (ix+5), include everything up to closing ')'.
        if (*p == '(')
        {
            while (*p && *p != ')') p++;
            if (*p == ')') p++;
            if (*p && *p != ' ' && *p != '\t') { while (*p && *p != ' ' && *p != '\t') p++; }
        }
        else
        {
            while (*p && *p != ' ' && *p != '\t') p++;
        }
        if (*p) *p++ = '\0';
    }
    if (ntok == 0) return -1;

    const char *mn = tok[0];
    const char *op1 = (ntok >= 2) ? tok[1] : NULL;
    const char *op2 = (ntok >= 3) ? tok[2] : NULL;
    uint16_t nn;
    int r, r2, rp, cc;
    int8_t disp;
    uint8_t prefix;

    // ---- Single-byte no-operand instructions ----
    if (strcmp(mn, "nop") == 0)   { out[0] = 0x00; return 1; }
    if (strcmp(mn, "rlca") == 0)  { out[0] = 0x07; return 1; }
    if (strcmp(mn, "rrca") == 0)  { out[0] = 0x0F; return 1; }
    if (strcmp(mn, "rla") == 0)   { out[0] = 0x17; return 1; }
    if (strcmp(mn, "rra") == 0)   { out[0] = 0x1F; return 1; }
    if (strcmp(mn, "daa") == 0)   { out[0] = 0x27; return 1; }
    if (strcmp(mn, "cpl") == 0)   { out[0] = 0x2F; return 1; }
    if (strcmp(mn, "scf") == 0)   { out[0] = 0x37; return 1; }
    if (strcmp(mn, "ccf") == 0)   { out[0] = 0x3F; return 1; }
    if (strcmp(mn, "halt") == 0)  { out[0] = 0x76; return 1; }
    if (strcmp(mn, "ret") == 0 && !op1) { out[0] = 0xC9; return 1; }
    if (strcmp(mn, "exx") == 0)   { out[0] = 0xD9; return 1; }
    if (strcmp(mn, "di") == 0)    { out[0] = 0xF3; return 1; }
    if (strcmp(mn, "ei") == 0)    { out[0] = 0xFB; return 1; }

    // ex af,af'
    if (strcmp(mn, "ex") == 0 && op1 && asmMatch(op1, "af") && op2 && asmMatch(op2, "af'"))
    { out[0] = 0x08; return 1; }
    // ex de,hl
    if (strcmp(mn, "ex") == 0 && op1 && asmMatch(op1, "de") && op2 && asmMatch(op2, "hl"))
    { out[0] = 0xEB; return 1; }
    // ex (sp),hl
    if (strcmp(mn, "ex") == 0 && op1 && strcmp(op1, "(sp)") == 0 && op2 && asmMatch(op2, "hl"))
    { out[0] = 0xE3; return 1; }
    // ex (sp),ix/iy
    if (strcmp(mn, "ex") == 0 && op1 && strcmp(op1, "(sp)") == 0 && op2)
    {
        if (asmMatch(op2, "ix")) { out[0] = 0xDD; out[1] = 0xE3; return 2; }
        if (asmMatch(op2, "iy")) { out[0] = 0xFD; out[1] = 0xE3; return 2; }
    }

    // ---- ED prefix no-operand ----
    if (strcmp(mn, "neg") == 0)  { out[0] = 0xED; out[1] = 0x44; return 2; }
    if (strcmp(mn, "retn") == 0) { out[0] = 0xED; out[1] = 0x45; return 2; }
    if (strcmp(mn, "reti") == 0) { out[0] = 0xED; out[1] = 0x4D; return 2; }
    if (strcmp(mn, "rrd") == 0)  { out[0] = 0xED; out[1] = 0x67; return 2; }
    if (strcmp(mn, "rld") == 0)  { out[0] = 0xED; out[1] = 0x6F; return 2; }
    if (strcmp(mn, "ldi") == 0)  { out[0] = 0xED; out[1] = 0xA0; return 2; }
    if (strcmp(mn, "cpi") == 0)  { out[0] = 0xED; out[1] = 0xA1; return 2; }
    if (strcmp(mn, "ini") == 0)  { out[0] = 0xED; out[1] = 0xA2; return 2; }
    if (strcmp(mn, "outi") == 0) { out[0] = 0xED; out[1] = 0xA3; return 2; }
    if (strcmp(mn, "ldd") == 0)  { out[0] = 0xED; out[1] = 0xA8; return 2; }
    if (strcmp(mn, "cpd") == 0)  { out[0] = 0xED; out[1] = 0xA9; return 2; }
    if (strcmp(mn, "ind") == 0)  { out[0] = 0xED; out[1] = 0xAA; return 2; }
    if (strcmp(mn, "outd") == 0) { out[0] = 0xED; out[1] = 0xAB; return 2; }
    if (strcmp(mn, "ldir") == 0) { out[0] = 0xED; out[1] = 0xB0; return 2; }
    if (strcmp(mn, "cpir") == 0) { out[0] = 0xED; out[1] = 0xB1; return 2; }
    if (strcmp(mn, "inir") == 0) { out[0] = 0xED; out[1] = 0xB2; return 2; }
    if (strcmp(mn, "otir") == 0) { out[0] = 0xED; out[1] = 0xB3; return 2; }
    if (strcmp(mn, "lddr") == 0) { out[0] = 0xED; out[1] = 0xB8; return 2; }
    if (strcmp(mn, "cpdr") == 0) { out[0] = 0xED; out[1] = 0xB9; return 2; }
    if (strcmp(mn, "indr") == 0) { out[0] = 0xED; out[1] = 0xBA; return 2; }
    if (strcmp(mn, "otdr") == 0) { out[0] = 0xED; out[1] = 0xBB; return 2; }

    // ---- im N ----
    if (strcmp(mn, "im") == 0 && op1)
    {
        if (op1[0] == '0') { out[0] = 0xED; out[1] = 0x46; return 2; }
        if (op1[0] == '1') { out[0] = 0xED; out[1] = 0x56; return 2; }
        if (op1[0] == '2') { out[0] = 0xED; out[1] = 0x5E; return 2; }
    }

    // ---- rst N ----
    if (strcmp(mn, "rst") == 0 && op1)
    {
        if (!asmParseNum(op1, &nn)) return -1;
        if ((nn & 0xC7) != 0 || nn > 0x38) return -1;
        out[0] = 0xC7 | (uint8_t) nn;
        return 1;
    }

    // ---- djnz / jr / jr cc ----
    if (strcmp(mn, "djnz") == 0 && op1)
    {
        if (!asmParseNum(op1, &nn)) return -1;
        int16_t rel = (int16_t)(nn - (curAddr + 2));
        if (rel < -128 || rel > 127) return -1;
        out[0] = 0x10; out[1] = (uint8_t)(int8_t) rel;
        return 2;
    }
    if (strcmp(mn, "jr") == 0 && op1)
    {
        cc = asmCC(op1);
        if (cc >= 0 && cc <= 3 && op2)
        {
            // jr cc, addr
            if (!asmParseNum(op2, &nn)) return -1;
            int16_t rel = (int16_t)(nn - (curAddr + 2));
            if (rel < -128 || rel > 127) return -1;
            out[0] = 0x20 | (uint8_t)(cc << 3);
            out[1] = (uint8_t)(int8_t) rel;
            return 2;
        }
        // jr addr
        if (!asmParseNum(op1, &nn)) return -1;
        int16_t rel = (int16_t)(nn - (curAddr + 2));
        if (rel < -128 || rel > 127) return -1;
        out[0] = 0x18; out[1] = (uint8_t)(int8_t) rel;
        return 2;
    }

    // ---- jp / jp cc / jp (hl) / jp (ix) / jp (iy) ----
    if (strcmp(mn, "jp") == 0 && op1)
    {
        if (strcmp(op1, "(hl)") == 0) { out[0] = 0xE9; return 1; }
        if (strcmp(op1, "(ix)") == 0) { out[0] = 0xDD; out[1] = 0xE9; return 2; }
        if (strcmp(op1, "(iy)") == 0) { out[0] = 0xFD; out[1] = 0xE9; return 2; }
        cc = asmCC(op1);
        if (cc >= 0 && op2)
        {
            if (!asmParseNum(op2, &nn)) return -1;
            out[0] = 0xC2 | (uint8_t)(cc << 3);
            out[1] = nn & 0xFF; out[2] = nn >> 8;
            return 3;
        }
        if (!asmParseNum(op1, &nn)) return -1;
        out[0] = 0xC3; out[1] = nn & 0xFF; out[2] = nn >> 8;
        return 3;
    }

    // ---- call / call cc ----
    if (strcmp(mn, "call") == 0 && op1)
    {
        cc = asmCC(op1);
        if (cc >= 0 && op2)
        {
            if (!asmParseNum(op2, &nn)) return -1;
            out[0] = 0xC4 | (uint8_t)(cc << 3);
            out[1] = nn & 0xFF; out[2] = nn >> 8;
            return 3;
        }
        if (!asmParseNum(op1, &nn)) return -1;
        out[0] = 0xCD; out[1] = nn & 0xFF; out[2] = nn >> 8;
        return 3;
    }

    // ---- ret cc ----
    if (strcmp(mn, "ret") == 0 && op1)
    {
        cc = asmCC(op1);
        if (cc >= 0) { out[0] = 0xC0 | (uint8_t)(cc << 3); return 1; }
    }

    // ---- push / pop rp2 (bc de hl af) ----
    if ((strcmp(mn, "push") == 0 || strcmp(mn, "pop") == 0) && op1)
    {
        if (asmMatch(op1, "ix")) { out[0] = 0xDD; out[1] = strcmp(mn,"push")==0 ? 0xE5 : 0xE1; return 2; }
        if (asmMatch(op1, "iy")) { out[0] = 0xFD; out[1] = strcmp(mn,"push")==0 ? 0xE5 : 0xE1; return 2; }
        rp = asmRp2(op1);
        if (rp >= 0) { out[0] = (strcmp(mn, "push") == 0 ? 0xC5 : 0xC1) | (uint8_t)(rp << 4); return 1; }
    }

    // ---- inc / dec r8 or rp ----
    if ((strcmp(mn, "inc") == 0 || strcmp(mn, "dec") == 0) && op1)
    {
        bool isDec = (strcmp(mn, "dec") == 0);
        if (asmMatch(op1, "ix")) { out[0] = 0xDD; out[1] = isDec ? 0x2B : 0x23; return 2; }
        if (asmMatch(op1, "iy")) { out[0] = 0xFD; out[1] = isDec ? 0x2B : 0x23; return 2; }
        // inc/dec (ix+d)
        prefix = asmParseIndexed(op1, &disp);
        if (prefix) { out[0] = prefix; out[1] = isDec ? 0x35 : 0x34; out[2] = (uint8_t) disp; return 3; }
        rp = asmRp(op1);
        if (rp >= 0) { out[0] = (isDec ? 0x0B : 0x03) | (uint8_t)(rp << 4); return 1; }
        r = asmReg8(op1);
        if (r >= 0) { out[0] = (isDec ? 0x05 : 0x04) | (uint8_t)(r << 3); return 1; }
    }

    // ---- ALU: add adc sub sbc and xor or cp — r8 or imm ----
    {
        static const struct { const char *name; uint8_t idx; bool hasA; } aluOps[] = {
            {"add", 0, true}, {"adc", 1, true}, {"sub", 2, false}, {"sbc", 3, true},
            {"and", 4, false}, {"xor", 5, false}, {"or", 6, false}, {"cp", 7, false},
        };
        for (int i = 0; i < 8; i++)
        {
            if (strcmp(mn, aluOps[i].name) != 0) continue;
            const char *operand;
            if (aluOps[i].hasA)
            {
                // "add a, r" or "add a, n" — skip "a" if present.
                if (op1 && op1[0] == 'a' && op2) operand = op2;
                else if (op1 && op1[0] == 'a' && !op2) return -1;  // "add a" alone
                else operand = op1;  // "sub r" style
                // add hl,rp / adc hl,rp / sbc hl,rp
                if (i == 0 && op1 && asmMatch(op1, "hl") && op2)
                {
                    rp = asmRp(op2);
                    if (rp >= 0) { out[0] = 0x09 | (uint8_t)(rp << 4); return 1; }
                }
                if (i == 1 && op1 && asmMatch(op1, "hl") && op2)
                {
                    rp = asmRp(op2);
                    if (rp >= 0) { out[0] = 0xED; out[1] = 0x4A | (uint8_t)(rp << 4); return 2; }
                }
                if (i == 3 && op1 && asmMatch(op1, "hl") && op2)
                {
                    rp = asmRp(op2);
                    if (rp >= 0) { out[0] = 0xED; out[1] = 0x42 | (uint8_t)(rp << 4); return 2; }
                }
                // add ix,rp / add iy,rp
                if (i == 0 && op1 && (asmMatch(op1, "ix") || asmMatch(op1, "iy")) && op2)
                {
                    uint8_t pfx = asmMatch(op1, "ix") ? 0xDD : 0xFD;
                    rp = asmRp(op2);
                    if (rp == 2) rp = 2;  // hl→ix/iy in this context
                    if (rp >= 0) { out[0] = pfx; out[1] = 0x09 | (uint8_t)(rp << 4); return 2; }
                }
            }
            else
            {
                operand = op1;
            }
            if (!operand) return -1;
            // Indexed: add a,(ix+d) etc.
            prefix = asmParseIndexed(operand, &disp);
            if (prefix) { out[0] = prefix; out[1] = 0x86 | (uint8_t)(i << 3); out[2] = (uint8_t) disp; return 3; }
            r = asmReg8(operand);
            if (r >= 0) { out[0] = 0x80 | (uint8_t)(i << 3) | (uint8_t) r; return 1; }
            if (asmParseNum(operand, &nn)) { out[0] = 0xC6 | (uint8_t)(i << 3); out[1] = nn & 0xFF; return 2; }
            return -1;
        }
    }

    // ---- CB prefix: rlc rrc rl rr sla sra sll srl / bit res set ----
    {
        static const struct { const char *name; uint8_t base; } shOps[] = {
            {"rlc",0x00},{"rrc",0x08},{"rl",0x10},{"rr",0x18},
            {"sla",0x20},{"sra",0x28},{"sll",0x30},{"srl",0x38},
        };
        for (int i = 0; i < 8; i++)
        {
            if (strcmp(mn, shOps[i].name) != 0) continue;
            if (!op1) return -1;
            // Indexed: rlc (ix+d) etc.
            prefix = asmParseIndexed(op1, &disp);
            if (prefix) { out[0] = prefix; out[1] = 0xCB; out[2] = (uint8_t) disp; out[3] = shOps[i].base | 6; return 4; }
            r = asmReg8(op1);
            if (r >= 0) { out[0] = 0xCB; out[1] = shOps[i].base | (uint8_t) r; return 2; }
            return -1;
        }
        static const struct { const char *name; uint8_t base; } bitOps[] = {
            {"bit", 0x40}, {"res", 0x80}, {"set", 0xC0},
        };
        for (int i = 0; i < 3; i++)
        {
            if (strcmp(mn, bitOps[i].name) != 0) continue;
            if (!op1 || !op2) return -1;
            int bit = op1[0] - '0';
            if (bit < 0 || bit > 7) return -1;
            // Indexed: bit n,(ix+d)
            prefix = asmParseIndexed(op2, &disp);
            if (prefix) { out[0] = prefix; out[1] = 0xCB; out[2] = (uint8_t) disp; out[3] = bitOps[i].base | (uint8_t)(bit << 3) | 6; return 4; }
            r = asmReg8(op2);
            if (r >= 0) { out[0] = 0xCB; out[1] = bitOps[i].base | (uint8_t)(bit << 3) | (uint8_t) r; return 2; }
            return -1;
        }
    }

    // ---- ld — the big one ----
    if (strcmp(mn, "ld") == 0 && op1 && op2)
    {
        // ld r,r'
        r = asmReg8(op1); r2 = asmReg8(op2);
        if (r >= 0 && r2 >= 0 && !(r == 6 && r2 == 6))
        { out[0] = 0x40 | (uint8_t)(r << 3) | (uint8_t) r2; return 1; }

        // ld r,n
        r = asmReg8(op1);
        if (r >= 0 && asmParseNum(op2, &nn))
        { out[0] = 0x06 | (uint8_t)(r << 3); out[1] = nn & 0xFF; return 2; }

        // ld rp,nn
        rp = asmRp(op1);
        if (rp >= 0 && asmParseNum(op2, &nn))
        { out[0] = 0x01 | (uint8_t)(rp << 4); out[1] = nn & 0xFF; out[2] = nn >> 8; return 3; }

        // ld ix/iy,nn
        if (asmMatch(op1, "ix") && asmParseNum(op2, &nn)) { out[0]=0xDD; out[1]=0x21; out[2]=nn&0xFF; out[3]=nn>>8; return 4; }
        if (asmMatch(op1, "iy") && asmParseNum(op2, &nn)) { out[0]=0xFD; out[1]=0x21; out[2]=nn&0xFF; out[3]=nn>>8; return 4; }

        // ld sp,hl/ix/iy
        if (asmMatch(op1, "sp") && asmMatch(op2, "hl")) { out[0] = 0xF9; return 1; }
        if (asmMatch(op1, "sp") && asmMatch(op2, "ix")) { out[0]=0xDD; out[1]=0xF9; return 2; }
        if (asmMatch(op1, "sp") && asmMatch(op2, "iy")) { out[0]=0xFD; out[1]=0xF9; return 2; }

        // ld (bc),a / ld (de),a
        if (strcmp(op1, "(bc)") == 0 && op2[0] == 'a') { out[0] = 0x02; return 1; }
        if (strcmp(op1, "(de)") == 0 && op2[0] == 'a') { out[0] = 0x12; return 1; }
        // ld a,(bc) / ld a,(de)
        if (op1[0] == 'a' && strcmp(op2, "(bc)") == 0) { out[0] = 0x0A; return 1; }
        if (op1[0] == 'a' && strcmp(op2, "(de)") == 0) { out[0] = 0x1A; return 1; }

        // ld (nn),a
        if (op1[0] == '(' && op2[0] == 'a')
        {
            char tmp[16]; int ti = 0;
            for (const char *s = op1 + 1; *s && *s != ')' && ti < 15; s++) tmp[ti++] = *s;
            tmp[ti] = '\0';
            if (asmParseNum(tmp, &nn)) { out[0]=0x32; out[1]=nn&0xFF; out[2]=nn>>8; return 3; }
        }
        // ld a,(nn)
        if (op1[0] == 'a' && op2[0] == '(')
        {
            char tmp[16]; int ti = 0;
            for (const char *s = op2 + 1; *s && *s != ')' && ti < 15; s++) tmp[ti++] = *s;
            tmp[ti] = '\0';
            if (asmParseNum(tmp, &nn)) { out[0]=0x3A; out[1]=nn&0xFF; out[2]=nn>>8; return 3; }
        }
        // ld (nn),hl
        if (op1[0] == '(' && asmMatch(op2, "hl"))
        {
            char tmp[16]; int ti = 0;
            for (const char *s = op1 + 1; *s && *s != ')' && ti < 15; s++) tmp[ti++] = *s;
            tmp[ti] = '\0';
            if (asmParseNum(tmp, &nn)) { out[0]=0x22; out[1]=nn&0xFF; out[2]=nn>>8; return 3; }
        }
        // ld hl,(nn)
        if (asmMatch(op1, "hl") && op2[0] == '(')
        {
            char tmp[16]; int ti = 0;
            for (const char *s = op2 + 1; *s && *s != ')' && ti < 15; s++) tmp[ti++] = *s;
            tmp[ti] = '\0';
            if (asmParseNum(tmp, &nn)) { out[0]=0x2A; out[1]=nn&0xFF; out[2]=nn>>8; return 3; }
        }
        // ld (nn),rp  (ED prefix)
        if (op1[0] == '(')
        {
            char tmp[16]; int ti = 0;
            for (const char *s = op1 + 1; *s && *s != ')' && ti < 15; s++) tmp[ti++] = *s;
            tmp[ti] = '\0';
            rp = asmRp(op2);
            if (rp >= 0 && asmParseNum(tmp, &nn))
            { out[0]=0xED; out[1]=0x43|(uint8_t)(rp<<4); out[2]=nn&0xFF; out[3]=nn>>8; return 4; }
            // ld (nn),ix/iy
            if (asmMatch(op2, "ix") && asmParseNum(tmp, &nn)) { out[0]=0xDD; out[1]=0x22; out[2]=nn&0xFF; out[3]=nn>>8; return 4; }
            if (asmMatch(op2, "iy") && asmParseNum(tmp, &nn)) { out[0]=0xFD; out[1]=0x22; out[2]=nn&0xFF; out[3]=nn>>8; return 4; }
        }
        // ld rp,(nn) (ED prefix)
        if (op2 && op2[0] == '(')
        {
            char tmp[16]; int ti = 0;
            for (const char *s = op2 + 1; *s && *s != ')' && ti < 15; s++) tmp[ti++] = *s;
            tmp[ti] = '\0';
            rp = asmRp(op1);
            if (rp >= 0 && asmParseNum(tmp, &nn))
            { out[0]=0xED; out[1]=0x4B|(uint8_t)(rp<<4); out[2]=nn&0xFF; out[3]=nn>>8; return 4; }
            if (asmMatch(op1, "ix") && asmParseNum(tmp, &nn)) { out[0]=0xDD; out[1]=0x2A; out[2]=nn&0xFF; out[3]=nn>>8; return 4; }
            if (asmMatch(op1, "iy") && asmParseNum(tmp, &nn)) { out[0]=0xFD; out[1]=0x2A; out[2]=nn&0xFF; out[3]=nn>>8; return 4; }
        }

        // ld r,(ix+d) / ld r,(iy+d)
        r = asmReg8(op1);
        if (r >= 0 && r != 6 && op2)
        {
            prefix = asmParseIndexed(op2, &disp);
            if (prefix) { out[0] = prefix; out[1] = 0x46 | (uint8_t)(r << 3); out[2] = (uint8_t) disp; return 3; }
        }
        // ld (ix+d),r / ld (iy+d),r
        if (op1[0] == '(' && op2)
        {
            prefix = asmParseIndexed(op1, &disp);
            r2 = asmReg8(op2);
            if (prefix && r2 >= 0 && r2 != 6)
            { out[0] = prefix; out[1] = 0x70 | (uint8_t) r2; out[2] = (uint8_t) disp; return 3; }
            // ld (ix+d),n
            if (prefix && asmParseNum(op2, &nn))
            { out[0] = prefix; out[1] = 0x36; out[2] = (uint8_t) disp; out[3] = nn & 0xFF; return 4; }
        }

        // ld i,a / ld r,a / ld a,i / ld a,r
        if (op1[0] == 'i' && op1[1] == '\0' && op2[0] == 'a') { out[0]=0xED; out[1]=0x47; return 2; }
        if (op1[0] == 'r' && op1[1] == '\0' && op2[0] == 'a') { out[0]=0xED; out[1]=0x4F; return 2; }
        if (op1[0] == 'a' && op2[0] == 'i' && op2[1] == '\0') { out[0]=0xED; out[1]=0x57; return 2; }
        if (op1[0] == 'a' && op2[0] == 'r' && op2[1] == '\0') { out[0]=0xED; out[1]=0x5F; return 2; }
    }

    // ---- in a,(n) / out (n),a ----
    if (strcmp(mn, "in") == 0 && op1 && op1[0] == 'a' && op2 && op2[0] == '(')
    {
        char tmp[8]; int ti = 0;
        for (const char *s = op2 + 1; *s && *s != ')' && ti < 7; s++) tmp[ti++] = *s;
        tmp[ti] = '\0';
        if (asmParseNum(tmp, &nn)) { out[0] = 0xDB; out[1] = nn & 0xFF; return 2; }
    }
    if (strcmp(mn, "out") == 0 && op1 && op1[0] == '(' && op2 && op2[0] == 'a')
    {
        char tmp[8]; int ti = 0;
        for (const char *s = op1 + 1; *s && *s != ')' && ti < 7; s++) tmp[ti++] = *s;
        tmp[ti] = '\0';
        if (asmParseNum(tmp, &nn)) { out[0] = 0xD3; out[1] = nn & 0xFF; return 2; }
    }

    // ---- ED in/out: in r,(c) / out (c),r ----
    if (strcmp(mn, "in") == 0 && op1 && op2 && strcmp(op2, "(c)") == 0)
    {
        r = asmReg8(op1);
        if (r >= 0) { out[0] = 0xED; out[1] = 0x40 | (uint8_t)(r << 3); return 2; }
    }
    if (strcmp(mn, "out") == 0 && op1 && strcmp(op1, "(c)") == 0 && op2)
    {
        r = asmReg8(op2);
        if (r >= 0) { out[0] = 0xED; out[1] = 0x41 | (uint8_t)(r << 3); return 2; }
    }

    // ---- db — raw byte(s) ----
    if (strcmp(mn, "db") == 0 || strcmp(mn, "defb") == 0)
    {
        int n = 0;
        for (int i = 1; i < ntok && n < 8; i++)
        {
            if (asmParseNum(tok[i], &nn)) out[n++] = nn & 0xFF;
            else return -1;
        }
        return n > 0 ? n : -1;
    }
    // ---- dw — raw word(s) ----
    if (strcmp(mn, "dw") == 0 || strcmp(mn, "defw") == 0)
    {
        int n = 0;
        for (int i = 1; i < ntok && n < 6; i++)
        {
            if (asmParseNum(tok[i], &nn)) { out[n++] = nn & 0xFF; out[n++] = nn >> 8; }
            else return -1;
        }
        return n > 0 ? n : -1;
    }

    return -1;
}
#endif  // TARGET_CPU_Z80

// ---------------------------------------------------------------------------
// Command: asm — interactive assembler for the active CPU
//   asm [addr]
// Enters interactive mode.  Type Z80 mnemonics, empty line or '.' to exit.
// Assembled bytes are written to virtual PSRAM.
// ---------------------------------------------------------------------------
static void cmdAsm(t_CPU *cpu, int argc, char **argv)
{
    if (!cpu || !CPU_PSRAM(cpu)) { shPuts("CPU/PSRAM not initialised.\r\n"); return; }

    // Parse address — bits 23:16 select virtual PSRAM bank.
    uint32_t fullAddr = (argc >= 2) ? parseAddr(argv[1]) : (uint32_t) cpuOps->getPC(cpu);
    uint8_t bank = (uint8_t)((fullAddr >> 16) & 0xFF);
    uint16_t addr = (uint16_t)(fullAddr & 0xFFFF);
    uint8_t *ram = CPU_PSRAM(cpu)->RAM;
    uint32_t ramSize = MEMORY_PAGE_BANKS * MEMORY_PAGE_SIZE;

    if (bank > 0)
        shPrintf("\r\n%s Assembler (bank %d) — enter mnemonics, '.' or empty line to exit.\r\n", cpuOps->name, bank);
    else
        shPrintf("\r\n%s Assembler — enter mnemonics, '.' or empty line to exit.\r\n", cpuOps->name);

    // Interactive line-by-line assembly loop.
    // We bypass the normal shell input and read lines directly.
    char lineBuf[DBGSH_LINE_MAX];
    int linePos = 0;

    while (1)
    {
        shPrintf("%04X: ", addr);
        tud_cdc_n_write_flush(DBGSH_CHANNEL);
        linePos = 0;

        // Read one line interactively.
        while (1)
        {
            // Keep USB, UART and watchdog alive while waiting for input.
            tud_task();
            pollUSBtoUART();
            watchdog_update();

            uint32_t avail = tud_cdc_n_available(DBGSH_CHANNEL);
            if (avail == 0) continue;

            uint8_t ch;
            tud_cdc_n_read(DBGSH_CHANNEL, &ch, 1);

            if (ch == '\r' || ch == '\n')
            {
                if (shell.echoEnabled) shPuts("\r\n");
                break;
            }
            if (ch == 0x03)  // Ctrl-C
            {
                if (shell.echoEnabled) shPuts("^C\r\n");
                lineBuf[0] = '.'; linePos = 1;
                break;
            }
            if (ch == '\b' || ch == 0x7F)
            {
                if (linePos > 0) { linePos--; if (shell.echoEnabled) shPuts("\b \b"); }
                continue;
            }
            if (ch < 0x20) continue;
            if (linePos < DBGSH_LINE_MAX - 1)
            {
                lineBuf[linePos++] = (char) ch;
                if (shell.echoEnabled) { char c = (char) ch; shWrite(&c, 1); }
            }
        }
        lineBuf[linePos] = '\0';

        // Exit conditions.
        if (linePos == 0 || strcmp(lineBuf, ".") == 0 || strcmp(lineBuf, "end") == 0)
            break;

        // Assemble the line.
        uint8_t code[8];
        int len = cpuOps->asmOneLine(lineBuf, code, addr);
        if (len <= 0)
        {
            shPuts("      *** Error\r\n");
            continue;
        }

        // Write to PSRAM (with bank offset) and display.
        shPrintf("      ");
        for (int i = 0; i < len; i++)
        {
            uint32_t offset = ((uint32_t) bank * MEMORY_PAGE_SIZE) + (uint16_t)(addr + i);
            ram[offset % ramSize] = code[i];
            shPrintf("%02X ", code[i]);
        }
        shPuts("\r\n");
        addr = (uint16_t)(addr + len);
    }
    shPrintf("Assembly ended at %04X.\r\n", addr);
}

// ---------------------------------------------------------------------------
// Command: busdiag — Show Z80 bus signal state and test physical reads.
//   busdiag           — snapshot all bus signals
//   busdiag read <n>  — attempt n physical byte reads from addr 0, log each
//   busdiag wait      — poll /WAIT pin for 1 second, report transitions
// ---------------------------------------------------------------------------
// Bus diagnostics decode the Z80 control bus (/M1, /MREQ, /IORQ, /BUSRQ, /BUSACK, /HALT) and
// the Z80 PIO state machines. The 6502 control bus is a different shape entirely.
#ifdef TARGET_CPU_Z80
static void cmdBusdiag(t_CPU *cpu, int argc, char **argv)
{
    // GPIO pin assignments from z80.pio defines.
    // Address: GPIO 0-15, Data: GPIO 16-23
    // /RD=24, /WR=25, /BUSACK=26, /HALT=27, /M1=28, /RFSH=29, /MREQ=30, /IORQ=31
    // /BUSRQ=32, /INT=33, /WAIT=34, CLK=35, /NMI=36, /RESET=38

    uint32_t lo = sio_hw->gpio_in;          // GPIO 0-31
    uint32_t hi = ((sio_hw_t *)0xd0000000)->gpio_hi_in;  // GPIO 32+

    shPrintf("--- Z80 Bus Signals ---\r\n");
    shPrintf("  ADDR  = %04X\r\n", lo & 0xFFFF);
    shPrintf("  DATA  = %02X\r\n", (lo >> 16) & 0xFF);
    shPrintf("  /RD=%d /WR=%d /MREQ=%d /IORQ=%d /M1=%d /RFSH=%d\r\n",
             (lo >> 24) & 1, (lo >> 25) & 1, (lo >> 30) & 1, (lo >> 31) & 1,
             (lo >> 28) & 1, (lo >> 29) & 1);
    shPrintf("  /HALT=%d /BUSACK=%d\r\n", (lo >> 27) & 1, (lo >> 26) & 1);
    shPrintf("  /BUSRQ=%d /INT=%d /WAIT=%d CLK=%d /NMI=%d /RESET=%d\r\n",
             (hi >> 0) & 1, (hi >> 1) & 1, (hi >> 2) & 1, (hi >> 3) & 1,
             (hi >> 4) & 1, (hi >> 6) & 1);

    if (argc >= 2 && strcmp(argv[1], "wait") == 0)
    {
        // Monitor bus state on every /WAIT transition for 2 seconds.
        shPrintf("Monitoring bus on /WAIT transitions (2s)...\r\n");
        int lastWait = -1;
        int count = 0;
        absolute_time_t t0 = get_absolute_time();
        absolute_time_t end = make_timeout_time_ms(2000);
        while (absolute_time_diff_us(get_absolute_time(), end) > 0)
        {
            int w = (((sio_hw_t *)0xd0000000)->gpio_hi_in >> 2) & 1;
            if (w != lastWait)
            {
                uint32_t glo = sio_hw->gpio_in;
                uint32_t ghi = ((sio_hw_t *)0xd0000000)->gpio_hi_in;
                int64_t tus = absolute_time_diff_us(t0, get_absolute_time());
                shPrintf("  t=%6lldus W=%d A=%04X D=%02X M1=%d MR=%d RD=%d IO=%d INT=%d CLK=%d\r\n",
                         tus, w,
                         glo & 0xFFFF, (glo >> 16) & 0xFF,
                         (glo >> 28) & 1, (glo >> 30) & 1, (glo >> 24) & 1, (glo >> 31) & 1,
                         (ghi >> 1) & 1, (ghi >> 3) & 1);
                lastWait = w;
                count++;
                if (count > 80) { shPrintf("  ... (truncated)\r\n"); break; }
            }
        }
        shPrintf("  %d transitions in 2s.\r\n", count);
    }
    else if (argc >= 2 && strcmp(argv[1], "cycle") == 0)
    {
        // Sample bus state rapidly for N ms, capturing one snapshot per /WAIT high→low edge.
        // This captures the ASIC bootstrap byte stream as it clocks instructions.
        int durationMs = (argc >= 3) ? atoi(argv[2]) : 500;
        if (durationMs < 10) durationMs = 10;
        if (durationMs > 5000) durationMs = 5000;

        shPrintf("Capturing bus cycles for %dms (/WAIT edges)...\r\n", durationMs);

        // Capture buffer in SRAM for speed.
        #define BUSDIAG_MAX_CAPTURES 256
        struct { uint16_t addr; uint8_t data; uint8_t flags; uint8_t flags2; int32_t tus; } cap[BUSDIAG_MAX_CAPTURES];
        int capCount = 0;
        int lastWait = 1;  // Start assuming /WAIT high.

        absolute_time_t t0 = get_absolute_time();
        absolute_time_t end = make_timeout_time_ms(durationMs);

        while (absolute_time_diff_us(get_absolute_time(), end) > 0 && capCount < BUSDIAG_MAX_CAPTURES)
        {
            uint32_t ghi = ((sio_hw_t *)0xd0000000)->gpio_hi_in;
            int w = (ghi >> 2) & 1;

            // Capture on /WAIT going LOW (ASIC starting to stretch a cycle).
            if (w == 0 && lastWait == 1)
            {
                uint32_t glo = sio_hw->gpio_in;
                cap[capCount].addr = glo & 0xFFFF;
                cap[capCount].data = (glo >> 16) & 0xFF;
                cap[capCount].flags = ((glo >> 28) & 1)        // bit 0: /M1
                                    | (((glo >> 30) & 1) << 1) // bit 1: /MREQ
                                    | (((glo >> 24) & 1) << 2) // bit 2: /RD
                                    | (((glo >> 31) & 1) << 3) // bit 3: /IORQ
                                    | (((ghi >> 1) & 1) << 4); // bit 4: /INT
                cap[capCount].flags2 = ((ghi >> 0) & 1)         // bit 0: /BUSRQ (GPIO32)
                                     | (((glo >> 26) & 1) << 1) // bit 1: /BUSACK (GPIO26)
                                     | (((ghi >> 3) & 1) << 2)  // bit 2: CLK (GPIO35)
                                     | (((glo >> 27) & 1) << 3) // bit 3: /HALT (GPIO27)
                                     | (((ghi >> 6) & 1) << 4); // bit 4: /RESET (GPIO38)
                cap[capCount].tus = (int32_t)absolute_time_diff_us(t0, get_absolute_time());
                capCount++;
            }
            lastWait = w;
        }

        // Print captures.
        for (int i = 0; i < capCount; i++)
        {
            shPrintf("  [%3d] t=%6dus A=%04X D=%02X /M1=%d /MR=%d /RD=%d /IO=%d /INT=%d /BRQ=%d /BAK=%d CLK=%d /HLT=%d /RST=%d\r\n",
                     i, cap[i].tus, cap[i].addr, cap[i].data,
                     cap[i].flags & 1, (cap[i].flags >> 1) & 1,
                     (cap[i].flags >> 2) & 1, (cap[i].flags >> 3) & 1,
                     (cap[i].flags >> 4) & 1,
                     cap[i].flags2 & 1, (cap[i].flags2 >> 1) & 1,
                     (cap[i].flags2 >> 2) & 1, (cap[i].flags2 >> 3) & 1,
                     (cap[i].flags2 >> 4) & 1);
        }
        shPrintf("  Captured %d cycles.\r\n", capCount);
        #undef BUSDIAG_MAX_CAPTURES
    }
    else if (argc >= 2 && strcmp(argv[1], "log") == 0)
    {
        // Dump the boot trace buffer captured from power-on.
        extern volatile struct { uint16_t addr; uint8_t data; uint8_t flags; } g_bootTrace[];
        extern volatile uint32_t g_bootTraceCount;
        extern volatile bool g_bootTraceActive;

        uint32_t count = g_bootTraceCount;
        if (count > 2048) count = 2048;

        int start = 0;
        int limit = (int)count;
        if (argc >= 3) start = atoi(argv[2]);
        if (argc >= 4) limit = start + atoi(argv[3]);
        if (start < 0) start = 0;
        if (limit > (int)count) limit = (int)count;

        shPrintf("Boot trace: %u entries captured%s (showing %d-%d)\r\n",
                 (unsigned)g_bootTraceCount, g_bootTraceActive ? " (active)" : " (stopped)", start, limit - 1);
        for (int i = start; i < limit; i++)
        {
            const char *type;
            uint8_t f = g_bootTrace[i].flags;
            if (f & 0x04) type = "IO";
            else if (f & 0x02) type = "WR";
            else if (f & 0x01) type = "M1";
            else type = "RD";

            shPrintf("  [%3d] %s %04X %02X\r\n", i, type, g_bootTrace[i].addr, g_bootTrace[i].data);
        }

        if (argc >= 2 && strcmp(argv[argc - 1], "clear") == 0)
        {
            g_bootTraceCount = 0;
            g_bootTraceActive = true;
            shPrintf("Boot trace cleared and re-enabled.\r\n");
        }
    }
    else if (argc >= 2 && strcmp(argv[1], "pio") == 0)
    {
        // Dump PIO state machine status — shows where each SM is stuck.
        shPrintf("PIO State Machine Status:\r\n");
        for (int p = 0; p < 3; p++)
        {
            PIO pio = (p == 0) ? pio0 : (p == 1) ? pio1 : pio2;
            shPrintf("  PIO%d: FSTAT=%08X IRQ=%02X\r\n", p,
                     (unsigned)pio->fstat, (unsigned)(pio->irq & 0xFF));
            for (int sm = 0; sm < 4; sm++)
            {
                uint32_t pc = pio_sm_get_pc(pio, sm);
                bool en = (pio->ctrl & (1u << (PIO_CTRL_SM_ENABLE_LSB + sm))) != 0;
                bool txfull = (pio->fstat & (1u << (PIO_FSTAT_TXFULL_LSB + sm))) != 0;
                bool txempty = (pio->fstat & (1u << (PIO_FSTAT_TXEMPTY_LSB + sm))) != 0;
                bool rxfull = (pio->fstat & (1u << (PIO_FSTAT_RXFULL_LSB + sm))) != 0;
                bool rxempty = (pio->fstat & (1u << (PIO_FSTAT_RXEMPTY_LSB + sm))) != 0;
                shPrintf("    SM%d: %s PC=%02d TX=%s RX=%s\r\n", sm,
                         en ? "ON " : "OFF", (int)pc,
                         txfull ? "FULL" : (txempty ? "EMPT" : "has "),
                         rxfull ? "FULL" : (rxempty ? "EMPT" : "has "));
            }
        }
    }
    else if (argc >= 2 && strcmp(argv[1], "clk") == 0)
    {
        // Measure CLK frequency by counting rising edges on GPIO 35 via tight polling.
        // Z80 is held during debug shell so this is safe.
        shPrintf("Measuring CLK frequency (10ms window)...\r\n");

        // Count rising edges in a tight loop.
        volatile uint32_t *hiIn = &((sio_hw_t *)0xd0000000)->gpio_hi_in;
        const uint32_t clkBit = (1u << 3);  // GPIO 35 = bit 3 in hi bank
        uint32_t edges = 0;
        int lastClk = (*hiIn & clkBit) ? 1 : 0;

        absolute_time_t t0 = get_absolute_time();
        absolute_time_t end = make_timeout_time_us(10000);  // 10ms
        while (absolute_time_diff_us(get_absolute_time(), end) > 0)
        {
            int clk = (*hiIn & clkBit) ? 1 : 0;
            if (clk && !lastClk)
                edges++;
            lastClk = clk;
        }
        int64_t elapsed = absolute_time_diff_us(t0, get_absolute_time());

        uint32_t freqHz = (uint32_t)((uint64_t)edges * 1000000ULL / (uint64_t)elapsed);
        shPrintf("  %lu edges in %lldus = %lu.%03lu MHz\r\n",
                 (unsigned long)edges, (long long)elapsed,
                 (unsigned long)(freqHz / 1000000),
                 (unsigned long)((freqHz % 1000000) / 1000));
    }
    else if (argc >= 3 && strcmp(argv[1], "read") == 0)
    {
        // Attempt physical reads with timeout detection.
        int count = atoi(argv[2]);
        if (count < 1) count = 1;
        if (count > 16) count = 16;

        shPrintf("Attempting %d physical reads from addr 0x0000...\r\n", count);

        for (int i = 0; i < count; i++)
        {
            int waitBefore = (((sio_hw_t *)0xd0000000)->gpio_hi_in >> 2) & 1;
            absolute_time_t start = get_absolute_time();
            uint8_t data = cpuOps->readPhysicalMem(cpu, (uint16_t)i);
            int64_t elapsed = absolute_time_diff_us(start, get_absolute_time());

            shPrintf("  [%02X] addr=%04X data=%02X /WAIT_before=%d elapsed=%lldus\r\n",
                     i, i, data, waitBefore, elapsed);

            if (elapsed > 100000)
            {
                shPrintf("  *** TIMEOUT — /WAIT likely stuck low\r\n");
                break;
            }
        }
    }
}
#endif  // TARGET_CPU_Z80

#ifdef TARGET_CPU_M6502

// ===========================================================================
// 6502 bring-up diagnostics
// ===========================================================================
// The Z80 'busdiag' and 'piodbg' decode a control bus and a set of PIO programs the 6502 does not
// have, so they are compiled out above and replaced here.
//
// These exist for first bring-up of a PICO6502 board, where nothing can be assumed to work: the
// point is to show what the pins are ACTUALLY doing rather than what the firmware believes. On the
// v2.3 interface that is a stronger check than it sounds, because the two clock phases have
// separate outward and return paths — CLK1/CLK2 are what we drive into the buffer, CLK1_IN/CLK2_IN
// are what comes back from the socket. Comparing the two tells a dead buffer apart from a dead
// clock, which is exactly the distinction the v2.2 board could not make.
// ===========================================================================

// One row of the signal table.
typedef struct
{
    const char *name;
    unsigned    pin;
    bool        activeLow;
    const char *note;
} t_M6502Signal;

// Everything on the 40-pin socket plus the v2.3 buffer control, in pin order where it helps.
static const t_M6502Signal m6502Signals[] = {
    {"PHI0  (in)",  M6502_PIN_CLK0,    false, "pin 37, host clock (absent on a 6512)"},
    {"PHI1  (out)", M6502_PIN_CLK1,    false, "pin 3,  driven by us in 6502 mode"},
    {"PHI2  (out)", M6502_PIN_CLK2,    false, "pin 39, driven by us in 6502 mode"},
    {"PHI1_IN",     M6502_PIN_CLK1_IN, false, "returned from the socket"},
    {"PHI2_IN",     M6502_PIN_CLK2_IN, false, "returned from the socket - ALL bus SMs sync on this"},
    {"SYNC",        M6502_PIN_SYNC,    false, "pin 7,  high for the opcode fetch cycle only"},
    {"R/~W",        M6502_PIN_RNW,     false, "pin 34, high = read"},
    {"RDY",         M6502_PIN_RDY,     false, "pin 2,  low stalls the CPU"},
    {"/IRQ",        M6502_PIN_nIRQ,    true,  "pin 4"},
    {"/NMI",        M6502_PIN_nNMI,    true,  "pin 6"},
    {"/RES",        M6502_PIN_nRES,    true,  "pin 40"},
    {"S.O.",        M6502_PIN_nSO,     true,  "pin 38, set-overflow"},
    {"DBE",         M6502_PIN_DBE,     false, "at the socket; low = host has taken the bus"},
    {"/OE_CLK",     M6502_PIN_OE_CLK,  true,  "PHI1/PHI2 output buffer enable"},
};
static const int m6502SignalCount = (int) (sizeof(m6502Signals) / sizeof(m6502Signals[0]));

// Sample the address and data buses straight from the SIO input register. Both live in the lower
// GPIO bank, so a single read is a coherent snapshot of all 24 lines.
static inline void m6502SampleBus(uint16_t *addr, uint8_t *data)
{
    uint32_t lo = sio_hw->gpio_in;
    *addr = (uint16_t) (lo & 0xFFFF);
    *data = (uint8_t) ((lo >> M6502_DATA_PIN_BASE) & 0xFF);
}

// Count rising edges on a pin over a fixed window, using the PWM slice in edge-counting mode.
// Returns Hz, or 0 if nothing is arriving. Only channel B (odd GPIO) can count edges; an even pin
// returns 0 with a note rather than silently reading as dead.
static uint32_t m6502MeasurePin(unsigned pin, bool *countable)
{
    *countable = (pwm_gpio_to_channel(pin) == PWM_CHAN_B);
    if (!*countable)
        return (0);

    uint slice = pwm_gpio_to_slice_num(pin);
    uint32_t windowUs = 10000;
    uint16_t count;

    // Remember how the pin was configured so a measurement cannot leave the interface broken.
    gpio_function_t savedFunc = gpio_get_function(pin);

    gpio_set_function(pin, GPIO_FUNC_PWM);
    pwm_config cfg = pwm_get_default_config();
    pwm_config_set_clkdiv_mode(&cfg, PWM_DIV_B_RISING);
    pwm_config_set_clkdiv(&cfg, 1);
    pwm_init(slice, &cfg, false);

    for (int pass = 0; pass < 2; pass++)
    {
        pwm_set_counter(slice, 0);
        pwm_set_enabled(slice, true);
        uint64_t startUs = time_us_64();
        while ((time_us_64() - startUs) < windowUs)
            tight_loop_contents();
        pwm_set_enabled(slice, false);
        count = pwm_get_counter(slice);
        if (count <= 60000)
            break;
        windowUs = 1000;   // Too fast for a 10ms window in 16 bits — retry shorter.
    }

    gpio_set_function(pin, savedFunc);

    return ((uint32_t) count * (1000000 / windowUs));
}

// ---------------------------------------------------------------------------
// Command: piodbg — PIO state machine diagnostics (6502)
//   piodbg
// Shows where each bus program was loaded, whether its state machine is enabled, what its program
// counter is and how full its FIFOs are. A state machine parked on the same PC across two dumps
// with a full TX FIFO is stalled waiting for a clock edge that is not arriving.
// ---------------------------------------------------------------------------
static void cmdPiodbg(t_CPU *cpu, int argc, char **argv)
{
    (void) cpu; (void) argc; (void) argv;

    const t_M6502PioSm *map;
    int count = M6502CPU_getPioMap(&map);
    PIO pios[3] = {pio0, pio1, pio2_hw};

    shPuts("\r\n--- 6502 PIO state machines ---\r\n");
    shPuts("  SM      PIO/SM  off  en  PC   TX  RX  stall  purpose\r\n");

    for (int i = 0; i < count; i++)
    {
        PIO pio = pios[map[i].pioIdx];
        uint sm = map[i].sm;

        bool enabled = (pio->ctrl & (1u << sm)) != 0;
        uint8_t pc = (uint8_t) (pio->sm[sm].addr & 0x1F);
        uint8_t txLevel = (uint8_t) ((pio->flevel >> (sm * 8)) & 0x0F);
        uint8_t rxLevel = (uint8_t) ((pio->flevel >> (sm * 8 + 4)) & 0x0F);
        bool stalled = (pio->fdebug & (1u << (PIO_FDEBUG_TXSTALL_LSB + sm))) != 0;

        shPrintf("  %-7s pio%d/%d  %3d  %-2s  %02X   %d   %d   %-5s  %s\r\n",
                 map[i].name, map[i].pioIdx, sm, map[i].offset,
                 enabled ? "y" : "N", pc, txLevel, rxLevel,
                 stalled ? "YES" : "-", map[i].purpose);
    }

    // Clear the sticky stall flags so the next dump reports fresh stalls rather than history.
    for (int p = 0; p < 3; p++)
        pios[p]->fdebug = 0xFFFFFFFF;

    shPuts("\r\n  'en'=N means the machine is not running. A PC that does not move between two\r\n");
    shPuts("  dumps, with stall=YES, means it is waiting on a clock edge that never comes.\r\n");
    shPuts("  Stall flags are cleared by this command, so run it twice to see live stalls.\r\n");
}

// ---------------------------------------------------------------------------
// Command: busdiag — 6502 bus diagnostics
//   busdiag            — one snapshot of every signal plus the address/data bus
//   busdiag clk        — measure PHI0 / PHI1_IN / PHI2_IN and compare
//   busdiag watch [n]  — n snapshots in quick succession, to see whether anything moves
// ---------------------------------------------------------------------------
static void cmdBusdiag(t_CPU *cpu, int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "clk") == 0)
    {
        shPuts("\r\n--- 6502 clocks ---\r\n");
        shPuts("  Measuring rising edges over a timed window. On a 6502 the host supplies PHI0 and\r\n");
        shPuts("  we generate PHI1/PHI2; on a 6512 the host supplies both phases and PHI0 is absent.\r\n\r\n");

        static const struct { const char *name; unsigned pin; } clks[] = {
            {"PHI0   (pin 37, host)", M6502_PIN_CLK0},
            {"PHI1_IN (at socket)",   M6502_PIN_CLK1_IN},
            {"PHI2_IN (at socket)",   M6502_PIN_CLK2_IN},
        };

        for (size_t i = 0; i < sizeof(clks) / sizeof(clks[0]); i++)
        {
            bool countable = false;
            uint32_t hz = m6502MeasurePin(clks[i].pin, &countable);
            if (!countable)
                shPrintf("  %-22s GPIO%-2u  (not measurable - even GPIO, PWM ch A cannot count)\r\n",
                         clks[i].name, clks[i].pin);
            else if (hz == 0)
                shPrintf("  %-22s GPIO%-2u  DEAD - no edges\r\n", clks[i].name, clks[i].pin);
            else
                shPrintf("  %-22s GPIO%-2u  %lu.%03lu MHz\r\n", clks[i].name, clks[i].pin,
                         (unsigned long) (hz / 1000000), (unsigned long) ((hz % 1000000) / 1000));
        }

        shPuts("\r\n  Reading these together localises a fault:\r\n");
        shPuts("    PHI0 dead                  -> the host is not clocking us (or a 6512 host).\r\n");
        shPuts("    PHI0 alive, PHI2_IN dead   -> we are not driving, or the clock buffer/OE_CLK is off.\r\n");
        shPuts("    PHI2_IN alive but wrong    -> divider or buffer fault; every bus SM syncs on it,\r\n");
        shPuts("                                  so nothing else will work until it is right.\r\n");
        return;
    }

    int repeats = 1;
    if (argc >= 2 && strcmp(argv[1], "watch") == 0)
    {
        repeats = (argc >= 3) ? (int) strtoul(argv[2], NULL, 0) : 8;
        if (repeats < 1) repeats = 1;
        if (repeats > 64) repeats = 64;
    }

    for (int r = 0; r < repeats; r++)
    {
        uint16_t addr;
        uint8_t data;
        m6502SampleBus(&addr, &data);

        if (repeats == 1)
        {
            shPuts("\r\n--- 6502 bus signals ---\r\n");
            for (int i = 0; i < m6502SignalCount; i++)
            {
                int level = gpio_get(m6502Signals[i].pin) ? 1 : 0;
                bool asserted = m6502Signals[i].activeLow ? (level == 0) : (level == 1);
                shPrintf("  %-12s GPIO%-2u = %d  %-9s %s\r\n",
                         m6502Signals[i].name, m6502Signals[i].pin, level,
                         asserted ? "(asserted)" : "", m6502Signals[i].note);
            }
            shPrintf("\r\n  Address bus A0-A15 = %04X\r\n", addr);
            shPrintf("  Data bus    D0-D7  = %02X\r\n", data);

            // The single most common bring-up failure is the whole bus reading as one value.
            if (addr == 0x0000 && data == 0x00)
                shPuts("\r\n  NOTE: address and data both read as all zeros - buffers disabled, or\r\n"
                       "        the socket is not powered/connected.\r\n");
            else if (addr == 0xFFFF && data == 0xFF)
                shPuts("\r\n  NOTE: address and data both read as all ones - nothing is driving the\r\n"
                       "        bus (floating with pull-ups), which is what an idle disconnected\r\n"
                       "        socket looks like.\r\n");

            shPrintf("\r\n  DBE override: %s\r\n",
                     (cpu && cpu->dbeOverride) ? "on  (DBE ignored - 6502 host)"
                                               : "off (host owns the bus when DBE is low)");
            if (cpu && M6502CPU_busReleased(cpu))
                shPuts("  Bus is currently RELEASED to the host - the emulation is paused.\r\n");

            // MOS 6510 (PICO6510 board): GPIO25/26/28/30/31/32 above are the on-chip port, not
            // SYNC/PHI1_IN/DBE/S.O./PHI1/PHI2 - their real meaning is this line.
            uint8_t pDdr, pData, pPins;
            if (M6502CPU_port6510State(&pDdr, &pData, &pPins))
            {
                uint8_t pRead = (uint8_t) ((pData & pDdr) | (pPins & ~pDdr & 0x3Fu) | (pData & ~pDdr & 0xC0u));
                shPrintf("\r\n  6510 I/O port (GPIO 25,26,28,32,30,31 = P0-P5; the SYNC..PHI2 rows above are these pins):\r\n"
                         "    DDR $00 = %02X   data latch = %02X   pins P5-P0 = %02X   $01 reads %02X\r\n",
                         pDdr, pData, pPins, pRead);
            }
        }
        else
        {
            shPrintf("  [%2d] A=%04X D=%02X  SYNC=%d R/W=%d PHI2_IN=%d DBE=%d RDY=%d /RES=%d\r\n",
                     r, addr, data,
                     gpio_get(M6502_PIN_SYNC), gpio_get(M6502_PIN_RNW),
                     gpio_get(M6502_PIN_CLK2_IN), gpio_get(M6502_PIN_DBE),
                     gpio_get(M6502_PIN_RDY), gpio_get(M6502_PIN_nRES));
            shFlush();
        }
    }

    if (repeats > 1)
        shPuts("\r\n  If nothing changes across the samples the bus is static - either the CPU is\r\n"
               "  held (check 'status'), the clock is not running ('busdiag clk'), or the\r\n"
               "  buffers are not enabled.\r\n");
}

#endif  // TARGET_CPU_M6502

#ifdef TARGET_CPU_Z80             // Z80 only: the 6502 machines refresh DRAM from video.
// ---------------------------------------------------------------------------
// Command: stall — Z80 execution stall monitor.
//
// A gap between emulLoopCount increments is a window in which the emulated Z80
// issued no bus cycles.  On a machine whose DRAM is refreshed only by the Z80's
// /RFSH (the Amstrad PCW), that window is a window with no refresh, and enough
// of them corrupt memory - stray pixels first, a crash minutes later.
//
// Read the BASELINE against the MAX, not the absolute numbers: the debug shell
// build runs one instruction per loop and the release build ~2ms worth, so the
// healthy gap differs hugely between them.  A max far above the baseline is the
// finding; a max close to it means execution is not stalling.
// ---------------------------------------------------------------------------
static void cmdStall(t_Z80CPU *cpu, int argc, char **argv)
{
    if (cpu == NULL)
    {
        shPuts("CPU not initialised.\r\n");
        return;
    }

    if (argc >= 2 && strcasecmp(argv[1], "reset") == 0)
    {
        Z80CPU_stallMonReset(cpu);
        shPuts("Stall monitor counters reset.\r\n");
        return;
    }

    if (!cpu->stallMon.enabled)
    {
        shPuts("Stall monitor is not running.\r\n");
        return;
    }

    {
        uint32_t nowMs   = to_ms_since_boot(get_absolute_time());
        uint32_t runMs   = nowMs - cpu->stallMon.startMs;
        uint32_t openGap = time_us_32() - cpu->stallMon.lastChangeUs;

        shPrintf("Z80 execution stall monitor - %lu.%03lus of observation\r\n",
                 (unsigned long)(runMs / 1000), (unsigned long)(runMs % 1000));
        shPrintf("  slices run     %lu\r\n", (unsigned long) cpu->stallMon.gapCount);
        shPrintf("  baseline gap   %lu us   (healthy inter-slice interval)\r\n",
                 (unsigned long) cpu->stallMon.minGapUs);
        shPrintf("  WORST gap      %lu us   at %lu.%03lus\r\n",
                 (unsigned long) cpu->stallMon.maxGapUs,
                 (unsigned long)(cpu->stallMon.maxGapAtMs / 1000),
                 (unsigned long)(cpu->stallMon.maxGapAtMs % 1000));
        shPrintf("  over 4ms       %lu   (past the DRAM refresh deadline)\r\n",
                 (unsigned long) cpu->stallMon.gapsOver4ms);
        shPrintf("  over 10ms      %lu\r\n", (unsigned long) cpu->stallMon.gapsOver10ms);
        shPrintf("  over 50ms      %lu\r\n", (unsigned long) cpu->stallMon.gapsOver50ms);
        if (openGap > 4000)
            shPrintf("  IN PROGRESS    %lu us and counting - the Z80 is stalled right now\r\n",
                     (unsigned long) openGap);
    }
}
#endif

// ---- CPU-neutral performance instruments: 'cpustat' and 'pcprof' (both engines) ------------------
// Retire counters, per engine: the 6502 core counts instructions and cycles inside m6502_run; the Z80
// engine counts M1 cycles (a prefixed instruction counts its prefix bytes too) and T-states per slice.
#ifdef TARGET_CPU_M6502
extern volatile uint32_t g_m6502InstrCount, g_m6502CycleCount;
#define CPU_RETIRE_INSTR()    (g_m6502InstrCount)
#define CPU_RETIRE_CYC()      (g_m6502CycleCount)
#define CPU_DEFAULT_HOST_HZ   2000000u
#elif defined(TARGET_CPU_M6809)
#define CPU_RETIRE_INSTR()    (g_m6809InstrCount)    // M6809CPU.h: one per LIC-flagged cycle.
#define CPU_RETIRE_CYC()      (g_m6809CycleCount)
#define CPU_DEFAULT_HOST_HZ   894886u                // Dragon: 14.31818MHz / 16.
#else
extern uint32_t          g_z80InstrCount;
extern volatile uint32_t g_z80CycleCount;
#define CPU_RETIRE_INSTR()    (*(volatile uint32_t *) &g_z80InstrCount)
#define CPU_RETIRE_CYC()      (g_z80CycleCount)
#define CPU_DEFAULT_HOST_HZ   4000000u
#endif

// cpustat: instructions/s + emulated-cycles/s between successive calls; the speed ratio vs the
// real host clock (one cycle per clock on both CPUs) is THE 1:1 scoreboard for every mode.
static void cmdCpuStat(t_CPU *cpu, int argc, char **argv)
{
    #ifdef TARGET_CPU_M6502
    {
        extern volatile uint32_t g_ioRdTimeouts;
        if (g_ioRdTimeouts) shPrintf("6512 I/O read capture timeouts: %lu\r\n", (unsigned long) g_ioRdTimeouts);
    }
    #endif
    (void) argc; (void) argv;
    static uint64_t lastUs = 0;
    static uint32_t lastInstr = 0, lastCyc = 0;
    uint64_t nowUs = time_us_64();
    uint32_t ni = CPU_RETIRE_INSTR(), nc = CPU_RETIRE_CYC();
    if (lastUs != 0 && nowUs > lastUs)
    {
        uint64_t dUs = nowUs - lastUs;
        uint32_t di = ni - lastInstr, dc = nc - lastCyc;         // wrap-safe unsigned deltas.
        uint64_t ips = ((uint64_t) di * 1000000ull) / dUs;
        uint64_t cps = ((uint64_t) dc * 1000000ull) / dUs;
        // Speed vs real = emulated cycles/s over the measured host clock (a real 6502 executes
        // one cycle per clock, so cps == hostClkHz is exactly 1:1).
        uint32_t hostHz = (cpu && cpu->hostClkHz > 100000u) ? cpu->hostClkHz : CPU_DEFAULT_HOST_HZ;
        uint32_t pct = (uint32_t) ((cps * 100ull) / hostHz);
        shPrintf("cpu: %lu instr/s, %lu emu-cyc/s, avg %lu.%lu cyc/instr, speed=%lu%% of real (%lu.%02luMHz host)\r\n",
                 (unsigned long) ips, (unsigned long) cps,
                 (unsigned long) (di ? dc / di : 0), (unsigned long) (di ? (dc % di) * 10 / di : 0),
                 (unsigned long) pct, (unsigned long) (hostHz / 1000000u),
                 (unsigned long) ((hostHz % 1000000u) / 10000u));
    }
    else
        shPuts("cpu: sampling started - call cpustat again for rates\r\n");
    lastUs = nowUs; lastInstr = ni; lastCyc = nc;
}

#ifndef BUILD_SIM
// pcprof: statistical PC profiler of Core 1 (see M6502CPU.c PC-SAMPLING PROFILER).
//   pcprof start   - clear and start sampling (20kHz)      pcprof stop - stop
//   pcprof [n]     - top n 32-byte blocks (default 40) with sample share; map with the build's ELF.
static void cmdPcProf(t_CPU *cpu, int argc, char **argv)
{
    (void) cpu;
    const uint32_t bins = PCPROF_BINS;
    if (argc >= 2 && strcasecmp(argv[1], "start") == 0)
    {
        if (!g_pcProfHist)
            g_pcProfHist = (volatile uint32_t *) calloc(bins, sizeof(uint32_t));
        if (!g_pcProfHist) { shPuts("pcprof: no memory for the histogram\r\n"); return; }
        if (g_pcProfOn) { g_pcProfReq = 2; for (int i = 0; i < 1000 && g_pcProfOn; i++) sleep_ms(1); }
        for (uint32_t i = 0; i < bins; i++) g_pcProfHist[i] = 0;
        g_pcProfFlash = g_pcProfOther = g_pcProfTotal = 0;
        g_pcProfReq = 1;
        shPuts("pcprof: sampling Core 1 at 20kHz - run the workload, then 'pcprof' to dump\r\n");
        return;
    }
    if (argc >= 2 && strcasecmp(argv[1], "stop") == 0)
    {
        g_pcProfReq = 2;
        shPuts("pcprof: stopped\r\n");
        return;
    }
    if (!g_pcProfHist || g_pcProfTotal == 0) { shPuts("pcprof: no samples - 'pcprof start' first\r\n"); return; }
    uint32_t n = (argc >= 2) ? (uint32_t) strtoul(argv[1], NULL, 0) : 40u;
    if (n == 0 || n > 200) n = 40;
    uint32_t tot = g_pcProfTotal;
    shPrintf("pcprof: %lu samples (%lus%s); flash/XIP %lu.%lu%%, other %lu.%lu%%\r\n",
             (unsigned long) tot, (unsigned long) (tot / 20000u), g_pcProfOn ? ", running" : "",
             (unsigned long) (g_pcProfFlash * 100ull / tot), (unsigned long) (g_pcProfFlash * 1000ull / tot % 10),
             (unsigned long) (g_pcProfOther * 100ull / tot), (unsigned long) (g_pcProfOther * 1000ull / tot % 10));
    // Top-n by repeated selection (n small; bins ~16.6K) - prints and does not modify the counts.
    uint32_t lastCnt = 0xFFFFFFFFu, lastIdx = 0xFFFFFFFFu;
    for (uint32_t k = 0; k < n; k++)
    {
        uint32_t best = 0, bi = 0xFFFFFFFFu;
        for (uint32_t i = 0; i < bins; i++)
        {
            uint32_t c = g_pcProfHist[i];
            // next in (count desc, index asc) order after (lastCnt, lastIdx)
            if (c == 0) continue;
            if (c > lastCnt || (c == lastCnt && i <= lastIdx)) continue;
            if (c > best || (c == best && i < bi)) { best = c; bi = i; }
        }
        if (bi == 0xFFFFFFFFu) break;
        shPrintf("  %08lX  %6lu  %2lu.%lu%%\r\n", (unsigned long) (PCPROF_RAM_BASE + (bi << PCPROF_SHIFT)), (unsigned long) best,
                 (unsigned long) (best * 100ull / tot), (unsigned long) (best * 1000ull / tot % 10));
        lastCnt = best; lastIdx = bi;
    }
}
#endif

#ifdef TARGET_CPU_M6502
// Diagnostic settle delay + sample phase applied to the data-bus sample - defined in M6502CPU.c.
extern volatile uint8_t g_dbgReadSettle;
/* g_dbgReadPhase: alias into g_engSw (M6502CPU.h) */
extern volatile uint8_t g_dbgWriteStrobes;
extern volatile uint8_t g_dbgIoPark;        // 1 = park the address bus off I/O after access (default); 0 = vanilla no-park.
extern volatile uint8_t g_dbgBusPipe;       // 1 = pipelined 1-cycle bus issue when timing allows (default); 0 = always serialized.
extern volatile uint32_t g_pipeFastCount, g_pipeSlowCount;  // pipeline fire-rate diagnostics.
extern volatile uint32_t g_ladderRungs;                     // active ladder rungs (1-4).
extern volatile uint32_t g_addrSetupCyc;                    // fall-to-address-drive gap (PIO cycles).
extern volatile uint8_t  g_wrAddrFirst;                     // wdrive order: 1 = address before R/W low.
extern volatile uint32_t g_rung1Delay;                      // first ladder rung's poll delay (PIO cycles).
extern volatile uint8_t  g_latchBelt;                       // read latch settle-to-low wait: 1 = on (6502), 0 = off (6512).
extern volatile uint8_t  g_latch6512;                       // 1 = the pre-fall 6512 read latch is loaded.
extern volatile uint32_t g_latchAgeCyc;                     // its pass delay (PIO cycles): sample age = 2d+4 cyc before the fall.
extern volatile uint32_t g_pipeHist[4];                     // fast-op latency histogram.
extern volatile uint32_t g_pushHist[4], g_pushMinCyc;       // pop-to-push turnaround forensics.
extern volatile uint32_t g_clsFetch, g_clsRead, g_clsWrite, g_clsStream;  // op-class census.
extern volatile uint32_t g_busRegionRd[16], g_busRegionWr[16], g_fillGuarded;   // bus traffic by 4K; guarded fills.
extern volatile uint8_t  g_burstSpec;                       // speculative opcode-burst bytes.
extern volatile uint16_t g_ioRegionLo, g_ioRegionHi;        // host I/O window (BBC preset).
extern volatile uint32_t g_missBranch, g_missEmpty, g_missIo;  // opcode-miss reasons.
extern volatile uint32_t g_shadowVerify, g_shadowMismatch, g_shadowFills;  // B2a shadow stats.
extern volatile uint32_t g_pageWrites;                                     // paging writes seen.
/* g_dbgServe: alias into g_engSw (M6502CPU.h) */                                       // B2b shadow-serve switch.
extern volatile uint8_t  g_dbgNatWr;                                       // native write switch.
extern volatile uint8_t  g_dbgStats;                                       // stats/profiler gate.
extern volatile uint32_t g_wrTestReq, g_wrTestMode;                        // LA write-test.
extern volatile uint16_t g_wrTestAddr;

// wrtest [seconds] [mode] [addr]: fire deterministic back-to-back writes for LA capture.
static void cmdWrTest(t_CPU *cpu, int argc, char **argv)
{
    (void) cpu;
    uint32_t secs = (argc >= 2) ? (uint32_t) strtoul(argv[1], NULL, 0) : 8u;
    if (secs < 1u)  secs = 1u;
    if (secs > 20u) secs = 20u;
    g_wrTestMode = (argc >= 3) ? (uint32_t) strtoul(argv[2], NULL, 0) : 0u;
    if (argc >= 4) g_wrTestAddr = (uint16_t) strtoul(argv[3], NULL, 0);
    shPrintf("wrtest: arming %lus mode=%lu addr=$%04X - ARM THE LA NOW, writes start immediately.\r\n",
             (unsigned long) secs, (unsigned long) g_wrTestMode, (unsigned) g_wrTestAddr);
    g_wrTestReq = secs;      // Core 1 picks it up next loop pass.
}
extern volatile uint32_t g_profHist[3][5], g_profCnt[3];                   // instr-time profiler.
extern volatile uint64_t g_profSum[3];


// cpuprof: per-instruction time distribution by bus class - decides where the interpreter
// campaign aims (uniform C compute vs slow-op tail). Buckets in CPU cycles @340MHz.
static void cmdCpuProf(t_CPU *cpu, int argc, char **argv)
{
    (void) cpu; (void) argc; (void) argv;
    static const char *cls[3] = {"pure ", "write", "gated"};
    shPuts("class  <425c  <680c <1360c <2720c   more      n  avg-cyc  (425c=1.25us=1:1 for 2.5-cyc instr)\r\n");
    for (int c = 0; c < 3; c++)
    {
        uint32_t n = g_profCnt[c];
        shPrintf("%s %6lu %6lu %6lu %6lu %6lu %8lu %7lu\r\n", cls[c],
                 (unsigned long) g_profHist[c][0], (unsigned long) g_profHist[c][1],
                 (unsigned long) g_profHist[c][2], (unsigned long) g_profHist[c][3],
                 (unsigned long) g_profHist[c][4], (unsigned long) n,
                 (unsigned long) (n ? (uint32_t) (g_profSum[c] / n) : 0));
    }
    for (int c = 0; c < 3; c++)
    {
        for (int b = 0; b < 5; b++) g_profHist[c][b] = 0;
        g_profSum[c] = 0; g_profCnt[c] = 0;
    }
}
extern volatile uint32_t g_shadowServe;                                    // shadow-served bytes.
extern volatile uint32_t g_slowBlkMap[8], g_slowBlkCount;                  // slow-settle quarantine.
extern volatile uint16_t g_wrvLo, g_wrvHi, g_wrvAddr[8];                   // write-verify diag.
extern volatile uint32_t g_wrvOk, g_wrvFail;
extern volatile uint8_t  g_wrvWrote[8], g_wrvGot[8], g_wrvIdx;
extern volatile uint8_t  g_wrHold;                                         // write data hold (PIO cyc).
extern volatile uint16_t g_shadowWrLo, g_shadowWrHi;                       // shadow write-through window.
extern volatile uint16_t g_shadowMmAddr[16];
extern volatile uint8_t  g_shadowMmShadow[16], g_shadowMmBus[16], g_shadowMmCls[16], g_shadowMmIdx;

void M6502CPU_setLadderRungs(uint32_t n);
/* g_dbgPipeFetch: alias into g_engSw (M6502CPU.h) */     // 1 = fast path for fetches too (suspect); 0 = fetches slow.  // 1 = vanilla single-cycle write (default); 2 = legacy double strobe.   // 0 = sample after PHI2 falls (default); 1 = sample during PHI2 high.

// readsettle <n> : extra PIO cycles of bus-settle delay inserted after CLK2 falls and before each
// data-bus sample. Sweep it on the real board to find where high-bit read corruption (e.g. $FFFC
// reading 0D instead of CD when D6/D7 have not risen) clears. 0 = original edge-aligned sample.
// psram : the PSRAM arena map - which driver holds which buffer, and what is left.
static void cmdPsram(t_CPU *cpu, int argc, char **argv)
{
    (void) cpu; (void) argc; (void) argv;
    PsramArena_Report();
    shPrintf("PSRAM arena: %lu KB free (see the console for the map)\r\n", (unsigned long) (PsramArena_Free() / 1024u));
}

static void cmdReadSettle(t_CPU *cpu, int argc, char **argv)
{
    (void) cpu;
    if (argc >= 2)
    {
        int n = (int) strtoul(argv[1], NULL, 0);
        if (n < 0 || n > 31) { shPuts("Range: 0-31 (0 = sample at the CLK2 edge, no settle).\r\n"); return; }
        g_dbgReadSettle = (uint8_t) n;
    }
    shPrintf("Read settle: %u PIO cycle(s) before the data bus is sampled (phase=%s).\r\n",
             g_dbgReadSettle, g_dbgReadPhase ? "HIGH" : "low");
}

// pipetest <iters> : Phase-0 pipeline harness (PIPELINE_REDESIGN.md). Requests a Core-1-paced mixed
// bus-op verification run (the rhythm that exposes pipeline corruption memtest cannot) and polls the
// result. The machine must be RUNNING (Core 1 services the request in its loop); the host OS state
// is trashed by the test - reset afterwards. Use with `buspipe on/off` to A/B a pipeline design.
static void cmdPipeTest(t_CPU *cpu, int argc, char **argv)
{
    t_M6502CPU *m = (t_M6502CPU *) cpu;
    if (!m) { shPuts("CPU not initialised.\r\n"); return; }
    if (m->hold) { shPuts("Machine is held - 'go' first (Core 1 services the test).\r\n"); return; }
    // NON-BLOCKING: `pipetest <N>` starts the run and RETURNS so Core 0's main loop keeps its normal
    // ESP32/SPI/USB/intercore activity going DURING the test (blocking here quiesced Core 0 - the one
    // real-execution ingredient the harness was missing: XIP/flash contention from Core 0's
    // flash-resident polling stalling Core 1 mid-protocol). `pipetest` alone fetches the results.
    if (argc >= 2)
    {
        // `pipetest io <N>`           : amplified focus = patterns 3+10 only (proven clean alone).
        // `pipetest mask <hex> <N>`   : run only the patterns whose bits are set (bit n = pattern
        //                               n, patterns 1-10) - delta-debug the failing combination.
        uint16_t mask = 0; int an = 1;
        if (strcasecmp(argv[1], "io") == 0) { mask = 0x0408; an = 2; }
        else if (strcasecmp(argv[1], "mask") == 0 && argc >= 3)
        {
            mask = (uint16_t) (strtoul(argv[2], NULL, 16) & 0x07FE);
            if (!mask) { shPuts("mask: hex bitmap, bit n = pattern n (1-10), e.g. 0x418\r\n"); return; }
            an = 3;
        }
        uint32_t iters = (argc > an) ? (uint32_t) strtoul(argv[an], NULL, 0) : 1;
        if (iters < 1) iters = 1;
        if (iters > (mask ? 2000000u : 100000u)) iters = mask ? 2000000u : 100000u;
        m->pipeTestDone = 0;
        m->pipeTestMask = mask;
        m->pipeTestStop = (argc > an + 1 && strcasecmp(argv[an + 1], "stop") == 0) ? 1 : 0;
        m->pipeTestReq  = iters;
        shPrintf("pipetest%s: %lu iteration(s) started on Core 1 (mask=%03X); Core 0 stays busy.\r\n"
                 "         Run `pipetest` (no args) for the results.\r\n",
                 mask ? " (masked)" : "", (unsigned long) iters,
                 (unsigned) (mask ? mask : 0x7FE));
        return;
    }
    if (m->pipeTestRunning || m->pipeTestReq) { shPuts("pipetest: still running...\r\n"); return; }
    if (!m->pipeTestDone) { shPuts("pipetest: no results - start with `pipetest <iters>`.\r\n"); return; }
    shPrintf("pipetest: %lu ops, %lu MISMATCHES%s\r\n",
             (unsigned long) m->pipeTestOps, (unsigned long) m->pipeTestErrors,
             m->pipeTestErrors ? "  <-- CORRUPTION REPRODUCED" : "  (clean)");
    for (int k = 0; k < 8 && m->pipeTestFail[k]; k++)
        shPrintf("    $%04lX: expected=$%02lX got=$%02lX  pat=%u %s\r\n",
                 (unsigned long) (m->pipeTestFail[k] >> 16),
                 (unsigned long) ((m->pipeTestFail[k] >> 8) & 0xFF),
                 (unsigned long) (m->pipeTestFail[k] & 0xFF),
                 (unsigned) (m->pipeTestFailPat[k] & 0x7F),
                 (m->pipeTestFailPat[k] & 0x80) ? "(transient - re-read OK, RAM intact)"
                                                : "(persistent - location holds wrong data)");
    shPuts("NOTE: host OS state trashed by the test - reset the machine.\r\n");
}

#ifdef INCLUDE_ACORN_DRIVERS
// bbc : BBC persona forensics - Master paging/CMOS state, plus LIVE toggles for the keyboard
// regression suspects (2026-09-27): the ROMSEL alias mask, individual sideways sockets (the
// fixed Master RAM banks 4-7), and the flash-restored CMOS. Toggle, CTRL+BREAK on the host,
// retest - a four-build bisect in one flash.
static void cmdBbc(t_CPU *cpu, int argc, char **argv)
{
    (void) cpu;
    if (argc >= 2 && strcasecmp(argv[1], "virt") == 0)
    {
        // The CPU's RAM as it sees it (VIRTUAL mode: the pico's image - 'dm p' shows the host's copy,
        // which is stale outside screen memory).
        if (argc >= 4 && strcasecmp(argv[2], "dm") == 0)
        {
            uint32_t a   = (uint32_t) strtoul(argv[3], NULL, 0);
            uint32_t len = (argc >= 5) ? (uint32_t) strtoul(argv[4], NULL, 0) : 0x40u;
            if (!g_virtRamHi)
            {
                shPuts("not in VIRTUAL mode - use 'dm p'\r\n");
                return;
            }
            for (uint32_t row = a; row < a + len && row < g_virtRamHi; row += 16)
            {
                char asc[17];
                shPrintf("%04lX ", (unsigned long) row);
                for (uint32_t i = 0; i < 16; i++)
                {
                    uint8_t b = (row + i < g_virtRamHi) ? M6502CPU_virtRead((uint16_t) (row + i)) : 0;
                    shPrintf(" %02X", b);
                    asc[i] = (b >= 32 && b < 127) ? (char) b : '.';
                }
                asc[16] = '\0';
                shPrintf("  |%s|\r\n", asc);
            }
            return;
        }
        if (argc >= 3 && strcasecmp(argv[2], "verify") == 0)
        {
            BBCVirt_DbgVerify(cpu, shPrintf);
            return;
        }
        if (argc >= 4 && strcasecmp(argv[2], "iotiming") == 0)
            BBCVirt_DbgIoTiming(strcasecmp(argv[3], "off") != 0);
        if (argc >= 4 && strcasecmp(argv[2], "timing") == 0)
            BBCVirt_DbgPhysTiming(strcasecmp(argv[3], "free") != 0);    // PHYSICAL: locked|free.
        if (argc >= 4 && strcasecmp(argv[2], "speed") == 0)
        {
            uint8_t m = 0xFF;
            if (strcasecmp(argv[3], "real") == 0)      m = 1;
            else if (strcasecmp(argv[3], "max") == 0)  m = 0;
            if (m == 0xFF)
            {
                shPuts("usage: bbc virt speed <real|max>\r\n");
                return;
            }
            BBCVirt_DbgSpeed(m);
        }
        BBCVirt_DbgReport(shPrintf);
        return;
    }
    if (argc >= 3 && strcasecmp(argv[1], "mask") == 0)
    {
        if (strcmp(argv[2], "0") != 0 && strcmp(argv[2], "1") != 0)
        {
            shPuts("usage: bbc mask <0|1>\r\n");
            return;
        }
        uint8_t v = BBCModelB_DbgAliasMask(argv[2][0] == '1');
        shPrintf("alias mask: %s (takes effect on the next ROMSEL write)\r\n", v ? "ON" : "OFF");
        return;
    }
    if (argc >= 4 && strcasecmp(argv[1], "socket") == 0)
    {
        if (strcmp(argv[3], "0") != 0 && strcmp(argv[3], "1") != 0)
        {
            shPuts("usage: bbc socket <n> <0|1>\r\n");
            return;
        }
        uint32_t skt = (uint32_t) strtoul(argv[2], NULL, 0);
        uint8_t  v   = BBCModelB_DbgSocket(skt, argv[3][0] == '1');
        shPrintf("socket %lu: %s%s\r\n", (unsigned long) skt,
                 (v & 1) ? "ENABLED" : "disabled", (v & 2) ? " (RAM)" : "");
        return;
    }
    if (argc >= 2 && strcasecmp(argv[1], "tape") == 0)
    {
        if (argc >= 3 && strcasecmp(argv[2], "rew") == 0)
            BBCCMT_DbgRewind();
        else if (argc >= 3 && strcasecmp(argv[2], "off") == 0)
            BBCCMT_DbgAttach(cpu, 0);
        else if (argc >= 3 && strcasecmp(argv[2], "on") == 0)
            BBCCMT_DbgAttach(cpu, 1);
        else if (argc >= 4 && strcasecmp(argv[2], "trace") == 0)
            BBCCMT_DbgTrace(strcasecmp(argv[3], "on") == 0);
        else if (argc >= 3 && strcasecmp(argv[2], "next") == 0)
            BBCCMT_DbgSelect(cpu, -1);
        else if (argc >= 4 && strcasecmp(argv[2], "sel") == 0)
            BBCCMT_DbgSelect(cpu, atoi(argv[3]));
        else
            BBCCMT_DbgStatus();
        return;
    }
    if (argc >= 2 && strcasecmp(argv[1], "net") == 0)
    {
        // bbc net [trace on|off]
        if (argc >= 4 && strcasecmp(argv[2], "trace") == 0 && strcasecmp(argv[3], "dump") == 0)
            BBCNet_DbgTraceDump();
        else if (argc >= 4 && strcasecmp(argv[2], "trace") == 0)
            BBCNet_DbgTrace(strcasecmp(argv[3], "on") == 0);
        else if (argc >= 4 && strcasecmp(argv[2], "lag") == 0)
            BBCNet_DbgLink((uint32_t) strtoul(argv[3], NULL, 0), argc >= 5 ? (uint32_t) strtoul(argv[4], NULL, 0) : 0u);
        else if (argc >= 4 && strcasecmp(argv[2], "tick") == 0)
            BBCNet_DbgTick((uint32_t) strtoul(argv[3], NULL, 0));
        else if (argc >= 4 && strcasecmp(argv[2], "stall") == 0)
            BBCNet_DbgStall((uint32_t) strtoul(argv[3], NULL, 0), argc >= 5 ? (uint32_t) strtoul(argv[4], NULL, 0) : 1u);
        else
            BBCNet_DbgStatus();
        return;
    }
    if (argc >= 2 && strcasecmp(argv[1], "fdc") == 0)
    {
        if (argc >= 4 && strcasecmp(argv[2], "trace") == 0)
            BBCFDC_DbgTrace(strcasecmp(argv[3], "on") == 0);
        else if (argc >= 4 && (argv[2][0] == '0' || argv[2][0] == '1') && argv[2][1] == '\0')
        {
            // bbc fdc <drive> <file|eject> [A|B] [auto|ssd|dsd|mmb]
            int side = (argc >= 5 && (argv[4][0] == 'B' || argv[4][0] == 'b')) ? 1 : 0;
            uint8_t kind = BBCFDC_KIND_AUTO;
            if (argc >= 6)
            {
                if      (strcasecmp(argv[5], "ssd") == 0) kind = BBCFDC_KIND_SSD;
                else if (strcasecmp(argv[5], "dsd") == 0) kind = BBCFDC_KIND_DSD;
                else if (strcasecmp(argv[5], "mmb") == 0) kind = BBCFDC_KIND_MMB;
                else if (strcasecmp(argv[5], "adf") == 0) kind = BBCFDC_KIND_ADF;
                else if (strcasecmp(argv[5], "adl") == 0) kind = BBCFDC_KIND_ADL;
                else if (strcasecmp(argv[5], "dds") == 0) kind = BBCFDC_KIND_DDS;
                else if (strcasecmp(argv[5], "ddd") == 0) kind = BBCFDC_KIND_DDD;
            }
            BBCFDC_ChangeDisk(cpu, argv[2][0] - '0', strcasecmp(argv[3], "eject") == 0 ? "" : argv[3], side, kind);
            ESP_sendVersionInfo(cpu);             // web GUI: refresh the mounted-image names now.
        }
        else
            BBCFDC_DbgStatus();
        return;
    }
    if (argc >= 3 && strcasecmp(argv[1], "steer") == 0)
    {
        // bbc steer on|off|<mask>  (mask bit 0 = $3000-$7FFF window, bit 1 = $C000-$DFFF window)
        int mask = strcasecmp(argv[2], "on") == 0 ? 3 : strcasecmp(argv[2], "off") == 0 ? 0 : (int) strtol(argv[2], NULL, 0);
        BBCModelB_DbgSteer(mask);
        return;
    }
    if (argc >= 2 && strcasecmp(argv[1], "ramdisc") == 0)
    {
        // bbc ramdisc [save]: RAM discs mounted, and write those with a persist path to the SD card.
        if (argc >= 3 && strcasecmp(argv[2], "save") == 0)
        {
            bool held = cpu->hold;
            if (!held)
            {
                cpu->hold = true;
                int timeout = 3000;
                while (!cpu->holdAck && timeout > 0) { sleep_ms(1); timeout--; }
            }
            int n = BBCFDC_RamSave() + BBCSCSI_RamSave();
            if (!held) cpu->hold = false;
            shPrintf("RAM discs: %d image%s written to the SD card\r\n", n, n == 1 ? "" : "s");
        }
        else
            shPrintf("RAM discs mounted: %u floppy, %u Winchester - 'bbc ramdisc save' writes those with a persist path; 'bbc fdc' / 'bbc scsi' list them\r\n",
                     (unsigned) BBCFDC_RamCount(), (unsigned) BBCSCSI_RamCount());
        return;
    }
    if (argc >= 2 && strcasecmp(argv[1], "rs423") == 0)
    {
        // bbc rs423 [trace on|off]
        if (argc >= 4 && strcasecmp(argv[2], "trace") == 0)
            BBCRS423_DbgTrace(strcasecmp(argv[3], "on") == 0);
        else
            BBCRS423_DbgStatus();
        return;
    }
    if (argc >= 2 && strcasecmp(argv[1], "ttx") == 0)
    {
        BBCTeletext_DbgStatus();
        return;
    }
    if (argc >= 2 && strcasecmp(argv[1], "prn") == 0)
    {
        // bbc prn [flush | real | virtual]
        if (argc >= 3 && strcasecmp(argv[2], "flush") == 0)        { BBCPrinter_Flush(); shPrintf("BBC PRN: the open job (if any) ends at the next poll\r\n"); }
        else if (argc >= 3 && strcasecmp(argv[2], "real") == 0)    BBCPrinter_SetReal((t_M6502CPU *) cpu, 1);
        else if (argc >= 3 && strcasecmp(argv[2], "virtual") == 0) BBCPrinter_SetReal((t_M6502CPU *) cpu, 0);
        else                                                        BBCPrinter_DbgStatus();
        return;
    }
    if (argc >= 2 && strcasecmp(argv[1], "jim") == 0)
    {
        BBCJim_DbgStatus();
        return;
    }
    if (argc >= 2 && strcasecmp(argv[1], "scsi") == 0)
    {
        // bbc scsi [trace on|off | dump <drive> <sector>]
        if (argc >= 4 && strcasecmp(argv[2], "trace") == 0)
            BBCSCSI_DbgTrace(strcasecmp(argv[3], "on") == 0);
        else if (argc >= 5 && strcasecmp(argv[2], "dump") == 0)
            BBCSCSI_DbgDump((uint8_t) strtoul(argv[3], NULL, 0), (uint32_t) strtoul(argv[4], NULL, 0));
        else
            BBCSCSI_DbgStatus();
        return;
    }
    if (argc >= 2 && strcasecmp(argv[1], "mmc") == 0)
    {
        // bbc mmc [trace on|off | rescan | dir [<path>] | clear]
        if (argc >= 4 && strcasecmp(argv[2], "trace") == 0)
            BBCMMC_DbgTrace(strcasecmp(argv[3], "on") == 0);
        else if (argc >= 3 && strcasecmp(argv[2], "clear") == 0)
            BBCMMC_DbgClearStats();
        else if (argc >= 3 && strcasecmp(argv[2], "rescan") == 0)
            BBCMMC_DbgRescan();
        else if (argc >= 3 && strcasecmp(argv[2], "dir") == 0)
            BBCMMC_DbgDir(argc >= 4 ? argv[3] : "");
        else
            BBCMMC_DbgStatus();
        return;
    }
    if (argc >= 2 && strcasecmp(argv[1], "oscheck") == 0)
    {
        BBCModelB_DbgOsCheck(cpu);
        return;
    }
    if (argc >= 2 && strcasecmp(argv[1], "cmosdef") == 0)
    {
        BBCModelB_DbgCmosDefaults();
        shPuts("CMOS reloaded with factory defaults (not committed) - CTRL+BREAK the host to re-read\r\n");
        return;
    }
    if (argc >= 2 && strcasecmp(argv[1], "cmos") == 0)
    {
        if (argc >= 3 && strcasecmp(argv[2], "learn") == 0)
        {
            shPuts(BBCModelB_DbgCmosLearn() ? "CMOS learning re-armed: the host's chip is copied as the MOS reads it - CTRL+BREAK, then *STATUS to read it all\r\n"
                                            : "no host chip to learn from (needs the virtual CMOS on a real Master)\r\n");
            return;
        }
        char line[320];
        BBCModelB_DbgCmosInfo(line, sizeof(line));
        shPuts(line); shPuts("\r\n");
        const uint8_t *cm = BBCModelB_DbgCmos();
        shPuts("regs 0-9 clock (sec,alm,min,alm,hr,alm,dow,date,mon,yr), 10-13 A/B/C/D, 14-63 CMOS 0-49:\r\n");
        for (int r = 0; r < 64; r += 16)
        {
            shPrintf("  %02d:", r);
            for (int i = 0; i < 16; i++)
                shPrintf(" %02X", cm[r + i]);
            shPuts("\r\n");
        }
        shPuts("subcommands: bbc cmos learn | bbc cmosdef\r\n");
        return;
    }
    shPrintf("master=%u  ACCCON=$%02X  ROMSEL(cur)=$%02X  alias mask=%s  TST toggles=%lu\r\n",
             BBCModelB_DbgMaster(), BBCModelB_DbgAccCon(), BBCModelB_DbgRomsel(),
             BBCModelB_DbgAliasMask(-1) ? "on" : "off",
             (unsigned long) BBCModelB_DbgTstToggles());
    const uint8_t *cmos = BBCModelB_DbgCmos();
    shPuts("CMOS (regs 0-13 clock/ctl, 14-63 config):\r\n");
    for (int r = 0; r < 64; r += 16)
    {
        shPrintf("  %02d:", r);
        for (int i = 0; i < 16; i++)
            shPrintf(" %02X", cmos[r + i]);
        shPuts("\r\n");
    }
    shPuts("subcommands: bbc mask <0|1> | bbc socket <n> <0|1> | bbc cmos [learn] | bbc cmosdef | bbc oscheck | bbc tape [rew|next|sel <1-6>|on|off|trace <on|off>]\r\n");
}
#endif  // INCLUDE_ACORN_DRIVERS

#ifdef INCLUDE_APPLE_DRIVERS
// aci : the Apple I virtual cassette interface - deck status, carousel and rewind.
static void cmdAci(t_CPU *cpu, int argc, char **argv)
{
    (void) cpu;
    if (argc >= 2 && strcasecmp(argv[1], "rew") == 0)
        AppleACI_DbgRewind();
    else if (argc >= 2 && strcasecmp(argv[1], "next") == 0)
        AppleACI_DbgSelect(-1);
    else if (argc >= 3 && strcasecmp(argv[1], "sel") == 0)
        AppleACI_DbgSelect(atoi(argv[2]));
    else
        AppleACI_DbgStatus();
}
#endif  // INCLUDE_APPLE_DRIVERS

// busstate : forensic dump of the live PIO bus-engine state - which SM is where, what is stuck.
// Usable from Core 0 while Core 1 is wedged; the SM program counters against the known offsets say
// exactly which wait/handshake deadlocked, ending blind iteration on pipeline faults.
static void cmdBusState(t_CPU *cpu, int argc, char **argv)
{
    (void) cpu; (void) argc; (void) argv;
    extern uint32_t m6502DbgSmState(uint32_t which);   // packed helper in M6502CPU.c
    uint32_t v;
    v = m6502DbgSmState(0);
    shPrintf("pio0: FSTAT=%08lX IRQ=%02lX  addrPC=%lu dataPC=%lu latchPC=%lu\r\n",
             (unsigned long) m6502DbgSmState(2), (unsigned long) (v >> 24),
             (unsigned long) ((v >> 16) & 0xFF), (unsigned long) ((v >> 8) & 0xFF), (unsigned long) (v & 0xFF));
    v = m6502DbgSmState(1);
    shPrintf("pio1: FSTAT=%08lX IRQ=%02lX  cyclePC=%lu\r\n",
             (unsigned long) m6502DbgSmState(3), (unsigned long) (v >> 24), (unsigned long) (v & 0xFF));
    v = m6502DbgSmState(4);
    shPrintf("prog offsets: addr=%lu(+fast) data=%lu latch=%lu(+fast) cycle=%lu\r\n",
             (unsigned long) ((v >> 24) & 0xFF), (unsigned long) ((v >> 16) & 0xFF),
             (unsigned long) ((v >> 8) & 0xFF), (unsigned long) (v & 0xFF));
}

// buspipe <on|off> : pipelined bus issue (see g_dbgBusPipe). ON = next op's address drives
// immediately when still early in the PHI2 low after the previous sample fall (1 host cycle per op,
// real-6502 pipelining); OFF = every op takes the serialized fresh-fall path (~2 cycles, the
// pre-pipeline behaviour) - the A/B for any suspected pipelining fault.
static void cmdBusPipe(t_CPU *cpu, int argc, char **argv)
{
    (void) cpu;
    if (argc >= 3 && strcasecmp(argv[1], "fetch") == 0)
    {
        g_dbgPipeFetch = (strcasecmp(argv[2], "on") == 0 || argv[2][0] == '1') ? 1 : 0;
    }
    else if (argc >= 3 && strcasecmp(argv[1], "rungs") == 0)
    {
        M6502CPU_setLadderRungs((uint32_t) strtoul(argv[2], NULL, 0));
    }
    else if (argc >= 3 && strcasecmp(argv[1], "burst") == 0)
    {
        uint32_t b = (uint32_t) strtoul(argv[2], NULL, 0);
        g_burstSpec = (uint8_t) (b < 1u ? 1u : (b > 6u ? 6u : b));
    }
    else if (argc >= 3 && strcasecmp(argv[1], "cap") == 0)
    {
        extern volatile uint8_t g_rxCap;               // outstanding-capture ceiling, 2..7.
        uint32_t v = (uint32_t) strtoul(argv[2], NULL, 0);
        g_rxCap = (uint8_t) (v < 2u ? 2u : (v > 7u ? 7u : v));
    }
    else if (argc >= 3 && strcasecmp(argv[1], "brburst") == 0)
    {
        extern volatile uint8_t g_brBurst;             // branch-target refill depth, 0 = burst.
        uint32_t v = (uint32_t) strtoul(argv[2], NULL, 0);
        g_brBurst = (uint8_t) (v > 6u ? 6u : v);
    }
    else if (argc >= 3 && strcasecmp(argv[1], "topup") == 0)
    {
        extern volatile uint8_t g_topupAt;             // top-up threshold, 0 = never.
        uint32_t v = (uint32_t) strtoul(argv[2], NULL, 0);
        g_topupAt = (uint8_t) (v > 3u ? 3u : v);
    }
    else if (argc >= 3 && strcasecmp(argv[1], "iochase") == 0)
    {
        extern volatile uint8_t g_dbgIoChase;
        g_dbgIoChase = (uint8_t) (strcasecmp(argv[2], "on") == 0 || argv[2][0] == '1');
        shPrintf("I/O chase (park after every I/O access): %s\r\n", g_dbgIoChase ? "ON" : "OFF");
    }
    else if (argc >= 4 && strcasecmp(argv[1], "iorange") == 0)
    {
        g_ioRegionLo = (uint16_t) strtoul(argv[2], NULL, 0);
        g_ioRegionHi = (uint16_t) strtoul(argv[3], NULL, 0);
        // Keep the core's serial-mode fetch overlap consistent with the (possibly live-toggled)
        // map: unknown map = overlap on, declared map = serve/stream engine.
        cpu->_M6502.pipelineFetch = (uint8_t) !(g_ioRegionHi > g_ioRegionLo);
    }
    else if (argc >= 2 && strcasecmp(argv[1], "slowclr") == 0)
    {
        for (int i = 0; i < 8; i++) g_slowBlkMap[i] = 0;
        g_slowBlkCount = 0;
    }
    else if (argc >= 3 && strcasecmp(argv[1], "serve") == 0)
    {
        g_dbgServe = (strcasecmp(argv[2], "on") == 0 || argv[2][0] == '1') ? 1 : 0;
    }
    else if (argc >= 3 && strcasecmp(argv[1], "natwr") == 0)
    {
        g_dbgNatWr = (strcasecmp(argv[2], "on") == 0 || argv[2][0] == '1') ? 1 : 0;
    }
    else if (argc >= 3 && strcasecmp(argv[1], "stats") == 0)
    {
        g_dbgStats = (strcasecmp(argv[2], "on") == 0 || argv[2][0] == '1') ? 1 : 0;
    }
    else if (argc >= 4 && strcasecmp(argv[1], "wrregion") == 0)
    {
        g_shadowWrLo = (uint16_t) strtoul(argv[2], NULL, 0);
        g_shadowWrHi = (uint16_t) strtoul(argv[3], NULL, 0);
    }
    else if (argc >= 3 && strcasecmp(argv[1], "wrhold") == 0)
    {
        uint32_t h = (uint32_t) strtoul(argv[2], NULL, 0);
        g_wrHold = (uint8_t) (h > 31u ? 31u : h);
    }
    else if (argc >= 3 && strcasecmp(argv[1], "wrverify") == 0)
    {
        if (strcasecmp(argv[2], "off") == 0)
        { g_wrvLo = g_wrvHi = 0; }
        else if (argc >= 4)
        { g_wrvLo = (uint16_t) strtoul(argv[2], NULL, 0); g_wrvHi = (uint16_t) strtoul(argv[3], NULL, 0); }
        g_wrvOk = g_wrvFail = 0; g_wrvIdx = 0;
    }
    else if (argc >= 2)
    {
        if      (strcasecmp(argv[1], "on")  == 0 || argv[1][0] == '1') g_dbgBusPipe = 1;
        else if (strcasecmp(argv[1], "off") == 0 || argv[1][0] == '0') g_dbgBusPipe = 0;
        else { shPuts("Usage: buspipe <on|off>|fetch <on|off>|rungs <1-4>|burst <1-6>|cap <2-7>|brburst <0-6>|topup <0-3>|iorange <lo> <hi>\r\n"); return; }
    }
    {
        uint32_t f = g_pipeFastCount, sl = g_pipeSlowCount, tot = f + sl;
        shPrintf("Bus pipeline: %s.  ops: fast=%lu slow=%lu (%lu%% fast)\r\n",
                 g_dbgBusPipe ? "ON (1-cycle ops when the issue window is met)" : "OFF (serialized 2-cycle ops)",
                 (unsigned long) f, (unsigned long) sl, (unsigned long) (tot ? (uint64_t) f * 100u / tot : 0));
        g_pipeFastCount = 0;
        g_pipeSlowCount = 0;
    }
    shPrintf("  fast-fetch: %s\r\n", g_dbgPipeFetch ? "ON (fetches use fast path too)" : "OFF (fetches serialized - reads only)");
    {
        extern volatile uint8_t g_rxCap, g_brBurst, g_topupAt;
        shPrintf("  stream economy: cap %u outstanding (2-7), brburst %u%s, topup at <=%u (0=off)\r\n",
                 (unsigned) g_rxCap, (unsigned) g_brBurst, g_brBurst ? " bytes" : " (= burst)", (unsigned) g_topupAt);
    }
    shPrintf("  ladder rungs: %lu of 4 (fall-sample latch v4); burst spec %u bytes; wr-hold %u cyc (~%uns)\r\n",
             (unsigned long) g_ladderRungs, (unsigned) g_burstSpec,
             (unsigned) g_wrHold, (unsigned) (g_wrHold * 3u));
    if (g_ioRegionHi > g_ioRegionLo)
        shPrintf("  I/O window: $%04X-$%04X (map-guard preset; persona/driver overrides)\r\n",
                 (unsigned) g_ioRegionLo, (unsigned) (g_ioRegionHi - 1u));
    else
        shPuts("  I/O window: DISABLED (vanilla-conservative: no deep spec, all writes barrier)\r\n");
    {
        uint32_t h0 = g_pipeHist[0], h1 = g_pipeHist[1], h2 = g_pipeHist[2], h3 = g_pipeHist[3];
        uint32_t ht = h0 + h1 + h2 + h3;
        shPrintf("  op latency: 1cyc=%lu%% 2cyc=%lu%% 3cyc=%lu%% more=%lu%% (window hit rate; n=%lu)\r\n",
                 (unsigned long) (ht ? (uint64_t) h0 * 100u / ht : 0),
                 (unsigned long) (ht ? (uint64_t) h1 * 100u / ht : 0),
                 (unsigned long) (ht ? (uint64_t) h2 * 100u / ht : 0),
                 (unsigned long) (ht ? (uint64_t) h3 * 100u / ht : 0), (unsigned long) ht);
        g_pipeHist[0] = g_pipeHist[1] = g_pipeHist[2] = g_pipeHist[3] = 0;
    }
    {
        uint32_t p0 = g_pushHist[0], p1 = g_pushHist[1], p2 = g_pushHist[2], p3 = g_pushHist[3];
        uint32_t pt = p0 + p1 + p2 + p3;
        shPrintf("  issue turnaround: <=200ns=%lu%% <=300=%lu%% <=500=%lu%% more=%lu%% min=%luns (n=%lu)\r\n",
                 (unsigned long) (pt ? (uint64_t) p0 * 100u / pt : 0),
                 (unsigned long) (pt ? (uint64_t) p1 * 100u / pt : 0),
                 (unsigned long) (pt ? (uint64_t) p2 * 100u / pt : 0),
                 (unsigned long) (pt ? (uint64_t) p3 * 100u / pt : 0),
                 (unsigned long) (g_pushMinCyc == 0xFFFFFF ? 0 : g_pushMinCyc * 1000u / 340u),
                 (unsigned long) pt);
        g_pushHist[0] = g_pushHist[1] = g_pushHist[2] = g_pushHist[3] = 0;
        g_pushMinCyc = 0xFFFFFF;
    }
    {
        uint32_t cf = g_clsFetch, cr = g_clsRead, cw = g_clsWrite, cs = g_clsStream;
        uint32_t tot = cf + cr + cw + cs;
        // Each streamed op = 1 host cycle (byte already fetched in a burst); each bus op
        // (fetch-that-drives, read, write) currently = ~2 host cycles (C turnaround wall).
        // Emulated-cycles per op now = (2*bus + 1*stream)/tot; the 1:1 target is 1.0.
        uint32_t est100 = tot ? (uint32_t) (((uint64_t)(2u*(cf+cr+cw) + cs) * 100u) / tot) : 0;
        shPrintf("  op class: fetch=%lu%% read=%lu%% write=%lu%% streamed=%lu%% "
                 "(n=%lu; ~%lu.%02lu host-cyc/op, 1.00=1:1)\r\n",
                 (unsigned long)(tot? (uint64_t)cf*100/tot:0), (unsigned long)(tot? (uint64_t)cr*100/tot:0),
                 (unsigned long)(tot? (uint64_t)cw*100/tot:0), (unsigned long)(tot? (uint64_t)cs*100/tot:0),
                 (unsigned long)tot, (unsigned long)(est100/100), (unsigned long)(est100%100));
        {
            // Bus traffic by 4K region (captures offered for filling + writes): where the ops that
            // still reach the bus live. Only regions with >= 1% of the traffic are shown.
            uint32_t rt = 0;
            for (int r = 0; r < 16; r++) rt += g_busRegionRd[r] + g_busRegionWr[r];
            if (rt)
            {
                shPuts("  bus by 4K (rd+wr % of bus traffic):");
                for (int r = 0; r < 16; r++)
                {
                    uint32_t v = g_busRegionRd[r] + g_busRegionWr[r];
                    if (v * 100u / rt >= 1u)
                        shPrintf(" $%X:%lu(w%lu)", r, (unsigned long) (v * 100u / rt), (unsigned long) (g_busRegionWr[r] * 100u / rt));
                }
                shPrintf("  guarded fills=%lu\r\n", (unsigned long) g_fillGuarded);
            }
        }
        uint32_t mb = g_missBranch, me = g_missEmpty, mi = g_missIo, mt = mb + me + mi;
        shPrintf("  opcode-miss: branch/jump=%lu%% stream-dry=%lu%% io=%lu%% (n=%lu of the bus-fetched opcodes)\r\n",
                 (unsigned long)(mt? (uint64_t)mb*100/mt:0), (unsigned long)(mt? (uint64_t)me*100/mt:0),
                 (unsigned long)(mt? (uint64_t)mi*100/mt:0), (unsigned long)mt);
        g_clsFetch = g_clsRead = g_clsWrite = g_clsStream = 0;
        for (int r = 0; r < 16; r++) { g_busRegionRd[r] = 0; g_busRegionWr[r] = 0; }
        g_missBranch = g_missEmpty = g_missIo = 0;
#ifndef BUILD_SIM
        {
            // Stall accounting - see STALLED in M6502CPU.c. Percent of Core-1 time since the last
            // dump (the window is only meaningful while 'buspipe stats on' was set throughout).
            extern volatile uint32_t g_stallCyc[4];
            static uint32_t s_stallT0 = 0;
            uint32_t now = timer_hw->timerawl, us = now - s_stallT0;
            uint64_t win = (uint64_t) us * (clock_get_hz(clk_sys) / 1000000u);
            uint32_t c0 = g_stallCyc[0], c1 = g_stallCyc[1], c2 = g_stallCyc[2], c3 = g_stallCyc[3];
            uint64_t cs = (uint64_t) c0 + c1 + c2 + c3;
            if (s_stallT0 && win)
                shPrintf("  stalls (%% of Core-1 time over %lu ms): bus-full=%lu.%lu data-wait=%lu.%lu gated=%lu.%lu "
                         "drain/fence=%lu.%lu  total=%lu%%  (compute = the rest)\r\n", (unsigned long) (us / 1000u),
                         (unsigned long) (c0 * 1000ull / win / 10), (unsigned long) (c0 * 1000ull / win % 10),
                         (unsigned long) (c1 * 1000ull / win / 10), (unsigned long) (c1 * 1000ull / win % 10),
                         (unsigned long) (c2 * 1000ull / win / 10), (unsigned long) (c2 * 1000ull / win % 10),
                         (unsigned long) (c3 * 1000ull / win / 10), (unsigned long) (c3 * 1000ull / win % 10),
                         (unsigned long) (cs * 100ull / win));
            else
                shPuts("  stalls: window started - run again for figures\r\n");
            g_stallCyc[0] = g_stallCyc[1] = g_stallCyc[2] = g_stallCyc[3] = 0;
            s_stallT0 = now ? now : 1;
        }
#endif
        shPrintf("  shadow: fills=%lu verified=%lu MISMATCH=%lu pageWr=%lu served=%lu serve=%s\r\n",
                 (unsigned long) g_shadowFills, (unsigned long) g_shadowVerify, (unsigned long) g_shadowMismatch,
                 (unsigned long) g_pageWrites, (unsigned long) g_shadowServe, g_dbgServe ? "ON" : "off");
        if (g_wrvHi > g_wrvLo || g_wrvOk || g_wrvFail)
        {
            shPrintf("  write-verify [$%04X-$%04X): ok=%lu FAIL=%lu\r\n",
                     (unsigned) g_wrvLo, (unsigned) g_wrvHi, (unsigned long) g_wrvOk, (unsigned long) g_wrvFail);
            uint32_t nS = g_wrvFail < 8u ? g_wrvFail : 8u;
            uint8_t  b  = (uint8_t) ((g_wrvIdx - nS) & 7u);
            for (uint32_t k = 0; k < nS; k++)
            {
                uint8_t i = (uint8_t) ((b + k) & 7u);
                shPrintf("    $%04X wrote=%02X readback=%02X\r\n", g_wrvAddr[i], g_wrvWrote[i], g_wrvGot[i]);
            }
        }
        if (g_slowBlkCount)
        {
            shPrintf("  slow-quarantine: %lu block(s) gated-only:", (unsigned long) g_slowBlkCount);
            for (uint32_t b = 0; b < 256u; b++)
                if ((g_slowBlkMap[b >> 5] >> (b & 31u)) & 1u)
                    shPrintf(" $%02lX00", (unsigned long) b);
            shPuts("\r\n");
        }
        if (g_shadowMismatch)
        {
            static const char *mmCls[5] = {"fastF","gateF","fastR","gateR","coll"};
            uint32_t nShow = g_shadowMismatch < 16u ? g_shadowMismatch : 16u;
            uint8_t  base  = (uint8_t) ((g_shadowMmIdx - nShow) & 15u);
            shPuts("  mismatch ring (oldest->newest of last 16):\r\n");
            for (uint32_t k = 0; k < nShow; k++)
            {
                uint8_t i = (uint8_t) ((base + k) & 15u);
                uint8_t c = g_shadowMmCls[i] < 5u ? g_shadowMmCls[i] : 4u;
                shPrintf("    $%04X shadow=%02X bus=%02X via %s\r\n",
                         g_shadowMmAddr[i], g_shadowMmShadow[i], g_shadowMmBus[i], mmCls[c]);
            }
        }
    }
}

// iopark <on|off> : master switch for I/O address parking (see g_dbgIoPark). OFF = the bus holds
// the last address between ops like the raw implementation - the vanilla-necessity A/B: soak with
// it off and watch TIME accuracy and keyboard reliability.
static void cmdIoPark(t_CPU *cpu, int argc, char **argv)
{
    (void) cpu;
    if (argc >= 2)
    {
        if      (strcasecmp(argv[1], "on")  == 0 || argv[1][0] == '1') g_dbgIoPark = 1;
        else if (strcasecmp(argv[1], "off") == 0 || argv[1][0] == '0') g_dbgIoPark = 0;
        else { shPuts("Usage: iopark <on|off>\r\n"); return; }
    }
    shPrintf("I/O address parking: %s.\r\n", g_dbgIoPark ? "ON (park after I/O access)" : "OFF (bus holds last address - vanilla test)");
}

// writestrobes <1|2> : number of PHI2 highs a write's R/W-low envelope spans. 1 = the vanilla 6502
// single-cycle write (default); 2 = the legacy double-strobe envelope kept for A/B comparison.
static void cmdWriteStrobes(t_CPU *cpu, int argc, char **argv)
{
    (void) cpu;
    if (argc >= 2)
    {
        int n = (int) strtoul(argv[1], NULL, 0);
        if (n < 1 || n > 2) { shPuts("Range: 1-2.\r\n"); return; }
        g_dbgWriteStrobes = (uint8_t) n;
    }
    shPrintf("Write strobes: %u PHI2 high(s) per write (%s).\r\n",
             g_dbgWriteStrobes, g_dbgWriteStrobes == 1 ? "vanilla 6502 single-cycle" : "legacy double strobe");
}

// readphase <hi|lo> : choose WHICH PHI2 phase the data bus is sampled in. 'lo' (default) samples after
// PHI2 falls - the original edge-aligned behaviour. 'hi' samples DURING PHI2 high, `readsettle` PIO
// cycles after the rising edge; sweep readsettle in this mode to walk the sample point across the active
// phase. Use when the falling-edge sample catches a released/stale bus (adjacent-byte-swap corruption).
static void cmdReadPhase(t_CPU *cpu, int argc, char **argv)
{
    (void) cpu;
    if (argc >= 2)
    {
        if      (argv[1][0] == 'h' || argv[1][0] == 'H' || argv[1][0] == '1') g_dbgReadPhase = 1;
        else if (argv[1][0] == 't' || argv[1][0] == 'T' || argv[1][0] == '2') g_dbgReadPhase = 2;  // laTch
        else if (strcasecmp(argv[1], "latch") == 0)                            g_dbgReadPhase = 2;
        else if (argv[1][0] == 'l' || argv[1][0] == 'L' || argv[1][0] == '0') g_dbgReadPhase = 0;
        else { shPuts("Usage: readphase <latch|hi|lo>\r\n"); return; }
    }
    shPrintf("Read phase: %s (settle=%u).\r\n",
             g_dbgReadPhase == 2 ? "LATCH - transparent latch, last pre-fall bus state (6502-faithful default)"
             : g_dbgReadPhase   ? "HIGH - sample during PHI2 high, settle cycles after the rise"
                                : "low - sample after PHI2 falls",
             g_dbgReadSettle);
}

// addrsetup <0-31> : the gap, in PIO cycles, between the detected PHI2 fall and the earliest address
// drive (the addr SM's tADS), live-patched. Default 15 = the Model B value. Sweep downwards on a
// 6512 host whose memory controller captures the CPU address early in the low (Master 128).
static void cmdAddrSetup(t_CPU *cpu, int argc, char **argv)
{
    (void) cpu;
    if (argc >= 2)
    {
        int n = (int) strtoul(argv[1], NULL, 0);
        if (n < 0 || n > 31) { shPuts("Range: 0-31 PIO cycles after the PHI2 fall.\r\n"); return; }
        M6502CPU_setAddrSetup((uint32_t) n);
    }
    shPrintf("Address setup: %lu PIO cycle(s) from the PHI2 fall to the address drive (default 15).\r\n",
             (unsigned long) g_addrSetupCyc);
}

// phi2rise [ns] : 6512 hosts only - ns after the host's PHI2 fall at which the firmware's copy rises
// (its fall follows the host's). The '245 data buffer opens with the copy, so an early rise puts write
// data on the bus during PHI1, as a CMOS 65C02/65SC12 does; the Master captures I/O write data ~85-145ns
// after the fall. 0 = plain level repeater. Reloads the clock SM live, so the CPU must be held.
static void cmdPhi2Rise(t_CPU *cpu, int argc, char **argv)
{
    if (argc >= 2)
    {
        if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }
        if (!ensureHeld(cpu)) return;
        int n = (int) strtol(argv[1], NULL, 0);
        if (n < 0 || n > 240) { shPuts("Range: 0-240 ns after the host's fall (0 = level repeater).\r\n"); return; }
        if (!M6502CPU_setPhi2Rise((uint32_t) n)) { shPuts("Not applicable: 6512 mode with the firmware clock copy only.\r\n"); return; }
    }
    shPrintf("PHI2 copy rise: %lu ns after the host's fall (0 = level repeater).\r\n", (unsigned long) M6502CPU_getPhi2Rise());
}

// wrorder <rw|addr> : order of the two write-drive instructions. rw (default, the 6502's) = R/W low then
// the address; addr = the address, then R/W low a cycle later. A 6512 host test (Master 128).
static void cmdWrOrder(t_CPU *cpu, int argc, char **argv)
{
    if (argc >= 2)
    {
        if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }
        if (!ensureHeld(cpu)) return;
        if      (strcasecmp(argv[1], "addr") == 0) M6502CPU_setWriteOrder(true);
        else if (strcasecmp(argv[1], "rw") == 0)   M6502CPU_setWriteOrder(false);
        else { shPuts("Usage: wrorder <rw|addr>\r\n"); return; }
    }
    shPrintf("Write drive order: %s\r\n", g_wrAddrFirst ? "ADDRESS first, R/W low one cycle later" : "R/W low first, then the address (6502 default)");
}

// rungdelay <0-31> : the first ladder rung's poll delay in PIO cycles (12 = the 6502's drive point ~50ns
// after the fall; 0 = drive ~15ns after it). A 6512 host (Master) test knob; patched live.
static void cmdRungDelay(t_CPU *cpu, int argc, char **argv)
{
    if (argc >= 2)
    {
        if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }
        if (!ensureHeld(cpu)) return;
        int n = (int) strtoul(argv[1], NULL, 0);
        if (n < 0 || n > 31) { shPuts("Range: 0-31 PIO cycles.\r\n"); return; }
        M6502CPU_setRung1Delay((uint32_t) n);
    }
    shPrintf("First rung poll delay: %lu PIO cycle(s) (6502 default 12).\r\n", (unsigned long) g_rung1Delay);
}

// latchbelt <on|off> : the read latch's `wait 0 gpio` between its irq-4 arm and the rise wait. On (6502
// default) = settle to the drive's low; off (6512 default) = no wait, so an early copy rise cannot push
// the capture a cycle late. Patched live.
static void cmdLatchBelt(t_CPU *cpu, int argc, char **argv)
{
    if (argc >= 2)
    {
        if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }
        if (!ensureHeld(cpu)) return;
        if      (strcasecmp(argv[1], "on") == 0)  M6502CPU_setLatchBelt(true);
        else if (strcasecmp(argv[1], "off") == 0) M6502CPU_setLatchBelt(false);
        else { shPuts("Usage: latchbelt <on|off>\r\n"); return; }
    }
    shPrintf("Latch belt: %s\r\n", g_latchBelt ? "ON (settle to the drive's low before the rise wait)" : "OFF (arm then wait for the rise)");
}

// latch6512 [on|off] : select the read latch program. off = the standard latch (BBC B's, the one that
// booted the Master to its prompt), on = the pre-fall m6502_latch_6512 experiment (then `latchage`).
static void cmdLatch6512(t_CPU *cpu, int argc, char **argv)
{
    if (argc >= 2)
    {
        if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }
        if (!ensureHeld(cpu)) return;
        bool on = (strcasecmp(argv[1], "on") == 0 || strcmp(argv[1], "1") == 0);
        M6502CPU_setLatch6512(on);
    }
    shPrintf("Read latch: %s\r\n", g_latch6512 ? "6512 pre-fall (m6502_latch_6512)" : "standard (m6502_latch)");
}

// latchage <0-31> : 6512 read latch pass delay d (PIO cycles). The pushed sample is 2d+4 cycles before
// the copy's fall was seen (~2d+4-7 cycles before the real fall): 8 = ~45ns before, like a 65SC12's tDSU.
static void cmdLatchAge(t_CPU *cpu, int argc, char **argv)
{
    if (argc >= 2)
    {
        if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }
        if (!ensureHeld(cpu)) return;
        int n = (int) strtoul(argv[1], NULL, 0);
        if (n < 0 || n > 31) { shPuts("Range: 0-31 PIO cycles.\r\n"); return; }
        if (!g_latch6512) { shPuts("Not applicable: the 6512 read latch is not loaded.\r\n"); return; }
        M6502CPU_setLatchAge((uint32_t) n);
    }
    shPrintf("6512 read latch: %s, pass delay %lu cyc (sample ~%lu cyc before the fall).\r\n",
             g_latch6512 ? "loaded" : "not loaded", (unsigned long) g_latchAgeCyc, (unsigned long) (2u * g_latchAgeCyc + 4u));
}

// clklock <ns> : 6512 clock follower edge lockout (0 = none, max 230). Pin 37 glitches when the bus is
// driven (ground bounce); the follower ignores the pin for this long after each edge it acts on.
static void cmdClkLock(t_CPU *cpu, int argc, char **argv)
{
    if (argc >= 2)
    {
        if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }
        if (!ensureHeld(cpu)) return;
        int n = (int) strtol(argv[1], NULL, 0);
        if (n < 0 || n > 230) { shPuts("Range: 0-230 ns (the host's shortest half is ~242 ns).\r\n"); return; }
        if (!M6502CPU_setClockLock((uint32_t) n)) { shPuts("Not applicable: 6512 mode with the firmware clock copy only.\r\n"); return; }
    }
    shPrintf("Clock edge lockout: %lu ns after each host PHI2 edge (0 = none).\r\n", (unsigned long) M6502CPU_getClockLock());
}

// clkcap [words] [copy] : capture the host clock on pin 37 (or, with `copy`, the firmware's PHI2 copy on
// CLK2_IN) - default 4096 words = 131072 samples, ~0.8ms at 165MHz - and print the pulse-width
// histogram, high and low separately, in 10ns bins, plus the first runs raw and a count of runs
// shorter than 230ns (glitches: no real half of a 2MHz host is that short). Works while the CPU runs.
static void cmdClkCap(t_CPU *cpu, int argc, char **argv)
{
    (void) cpu;
    uint32_t src = 0;                                   // 0 = pin 37 (CLK0), 1 = the copy (CLK2_IN), 2 = pin 3 sense (CLK1_IN)
    uint32_t words = 4096u;
    bool quiet = false;                                 // park the copy drive (pin 39 hi-Z) during the capture: a crosstalk test.
    uint32_t load = 0;                                  // 1 = Core 0 streams PSRAM reads, 2 = flash reads during the capture: a noise-source test.
    for (int i = 1; i < argc; i++)
    {
        if (strcasecmp(argv[i], "copy") == 0) src = 1;
        else if (strcasecmp(argv[i], "phi1") == 0) src = 2;
        else if (strcasecmp(argv[i], "host") == 0) src = 0;
        else if (strcasecmp(argv[i], "quiet") == 0) quiet = true;
        else if (strcasecmp(argv[i], "psram") == 0) load = 1;
        else if (strcasecmp(argv[i], "flash") == 0) load = 2;
        else words = (uint32_t) strtoul(argv[i], NULL, 0);
    }
    if (quiet)
    {
        if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }
        if (!ensureHeld(cpu)) return;
        if (!M6502CPU_clockCopyPark()) { shPuts("quiet: no 6512 clock copy to park (6502 mode or phi2wired).\r\n"); return; }
        busy_wait_us(50);
    }
    static const char *srcName[3] = {"HOST (pin 37 / CLK0)", "COPY (CLK2_IN)", "PHI1 (pin 3 / CLK1_IN)"};
    if (words < 64) words = 64;
    if (words > 16384) words = 16384;
    uint32_t *buf = (uint32_t *) malloc(words * sizeof(uint32_t));
    if (!buf) { shPuts("malloc failed.\r\n"); return; }
    uint32_t ps = M6502CPU_clockCapture(buf, words, src, load);
    if (quiet) M6502CPU_clockCopyResume();
    if (!ps) { free(buf); shPuts("clkcap: PIO 2 has no room for the sampler.\r\n"); return; }

    // Run-length histogram: bins of 10ns up to 2us, high and low separately.
    #define CC_BINS DBGSH_CC_BINS
    uint32_t *histHi = s_ccHistHi, *histLo = s_ccHistLo;   // PSRAM arena (see s_shellPtr).
    memset(histHi, 0, CC_BINS * sizeof(uint32_t)); memset(histLo, 0, CC_BINS * sizeof(uint32_t));
    uint32_t runs = 0, run = 0, firstRuns = 0;
    int level = (int) (buf[0] & 1u);
    char raw[256]; int rp = 0;
    for (uint32_t w = 0; w < words; w++)
        for (uint32_t b = 0; b < 32; b++)
        {
            int s = (int) ((buf[w] >> b) & 1u);
            if (s == level) { run++; continue; }
            uint32_t ns = (uint32_t) (((uint64_t) run * ps) / 1000u);
            uint32_t bin = ns / 10u; if (bin >= CC_BINS) bin = CC_BINS - 1;
            if (level) histHi[bin]++; else histLo[bin]++;
            if (firstRuns < 24 && rp < (int) sizeof(raw) - 12)
            { rp += snprintf(raw + rp, sizeof(raw) - rp, "%c%lu ", level ? 'H' : 'L', (unsigned long) ns); firstRuns++; }
            runs++; level = s; run = 1;
        }
    uint32_t shortHi = 0, shortLo = 0;
    for (uint32_t i = 0; i < 23; i++) { shortHi += histHi[i]; shortLo += histLo[i]; }
    shPrintf("clkcap %s%s%s: %lu samples @ %lu ps, %lu edges, runs <230ns: %lu high %lu low%s\r\n", srcName[src], quiet ? " [copy drive PARKED, pin 39 hi-Z]" : "",
             load == 1 ? " [Core 0 streaming PSRAM]" : load == 2 ? " [Core 0 streaming flash]" : "",
             (unsigned long) (words * 32u), (unsigned long) ps, (unsigned long) runs, (unsigned long) shortHi, (unsigned long) shortLo,
             M6502CPU_traceStalled() ? "  ** RXSTALL flagged **" : "");
    if (M6502CPU_traceStalled())
        shPrintf("  (RXSTALL first seen at DMA word %ld of %lu)\r\n", (long) M6502CPU_traceStallAt(), (unsigned long) words);
    shPrintf("  edge pairs: %lu; 2 MHz cycles in the window: %lu\r\n", (unsigned long) (runs / 2u), (unsigned long) (((uint64_t) words * 32u * ps) / 500000000ull));
    shPrintf("  first runs (ns): %s\r\n", raw);
    int col = 0;
    shPuts("  HIGH widths (ns: count):");
    for (uint32_t i = 0; i < CC_BINS; i++) if (histHi[i]) { shPrintf(" %lu:%lu", (unsigned long) (i * 10u), (unsigned long) histHi[i]); if (++col % 12 == 0) shPuts("\r\n    "); }
    col = 0;
    shPuts("\r\n  LOW  widths (ns: count):");
    for (uint32_t i = 0; i < CC_BINS; i++) if (histLo[i]) { shPrintf(" %lu:%lu", (unsigned long) (i * 10u), (unsigned long) histLo[i]); if (++col % 12 == 0) shPuts("\r\n    "); }
    shPuts("\r\n");
    #undef CC_BINS
    free(buf);
}

// clkfly [on|off] : the 6512 flywheel PHI2 copy (predictive, glitch-immune) vs the edge follower.
static void cmdClkFly(t_CPU *cpu, int argc, char **argv)
{
    if (argc >= 2)
    {
        if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }
        if (!ensureHeld(cpu)) return;
        bool on = (strcasecmp(argv[1], "on") == 0 || strcmp(argv[1], "1") == 0);
        if (!M6502CPU_setClockFly(on)) { shPuts("Not applicable: 6512 mode with the firmware clock copy only.\r\n"); return; }
    }
    shPrintf("6512 PHI2 copy: %s\r\n", M6502CPU_getClockFly() ? "FLYWHEEL (predictive 250/250, resync window)" : "edge follower (phi2rise)");
}

// flyfall <0-90> : 6512 flywheel - the copy's fall trails the host's by this many ns (a 65SC12's PHI2
// OUT lag). Sets the write-data hold past the host fall and the pre-fall read sample point.
static void cmdFlyFall(t_CPU *cpu, int argc, char **argv)
{
    if (argc >= 2)
    {
        if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }
        if (!ensureHeld(cpu)) return;
        uint32_t n = (uint32_t) strtoul(argv[1], NULL, 0);
        if (n > 90) { shPuts("Range: 0-90 ns.\r\n"); return; }
        if (!M6502CPU_setFlyFall(n)) { shPuts("Not applicable: 6512 flywheel mode only.\r\n"); return; }
    }
    shPrintf("Flywheel copy fall delay: %lu ns after the host's fall.\r\n", (unsigned long) M6502CPU_getFlyFall());
}

// fetchecho [on|off|auto] : 6512 Master host - echo pico-served opcode fetches on the bus with SYNC
// (auto = while ACCCON.E is set). Prints the echo count and the live ACCCON copy the driver observed.
static void cmdFetchEcho(t_CPU *cpu, int argc, char **argv)
{
    extern volatile uint8_t g_fetchEcho, g_fetchEchoMode;
    extern volatile uint32_t g_fetchEchoCount;
    (void) cpu;
    if (argc >= 2)
    {
        if (strcasecmp(argv[1], "on") == 0)        { g_fetchEchoMode = 1; g_fetchEcho = 1; }
        else if (strcasecmp(argv[1], "off") == 0)  { g_fetchEchoMode = 0; g_fetchEcho = 0; }
        else if (strcasecmp(argv[1], "auto") == 0) { g_fetchEchoMode = 2; }
        else { shPuts("Usage: fetchecho [on|off|auto]\r\n"); return; }
    }
    extern volatile uint32_t g_fetchOpCalls, g_fetchOpNonBus, g_fetchOpPhys, g_fetchOpReadMem, g_fetchOpFast;
    shPrintf("Fetch echo: mode %s, currently %s, %lu echoes so far\r\n",
             g_fetchEchoMode == 0 ? "OFF" : g_fetchEchoMode == 1 ? "ON" : "auto (ACCCON.E)", g_fetchEcho ? "active" : "idle",
             (unsigned long) g_fetchEchoCount);
    shPrintf("  opcode sources: fast/stream %lu, classic %lu (on-chip %lu, physical %lu, per-address %lu)\r\n",
             (unsigned long) g_fetchOpFast, (unsigned long) g_fetchOpCalls, (unsigned long) g_fetchOpNonBus,
             (unsigned long) g_fetchOpPhys, (unsigned long) g_fetchOpReadMem);
}

// dbedrive [on|off] : 6512 - the RP2350 drives the socket's DBE node high so the board's buffers stay
// enabled through PHI1 (the Master feeds DBE from PHI2 OUT). Only where GPIO28 reaches pin 36 directly.
static void cmdDbeDrive(t_CPU *cpu, int argc, char **argv)
{
    if (argc >= 2)
    {
        if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }
        if (!ensureHeld(cpu)) return;
        bool on = (strcasecmp(argv[1], "on") == 0 || strcmp(argv[1], "1") == 0);
        if (!M6502CPU_setDbeDrive(on)) { shPuts("Not applicable: 6512 mode only.\r\n"); return; }
    }
    shPrintf("DBE node: %s\r\n", M6502CPU_getDbeDrive() ? "DRIVEN HIGH by the RP2350 (GPIO28 output)" : "sensed (GPIO28 input)");
}

// clkdrive <2|4|8|12> [slow|fast] : pad drive of GPIO29, the copy's output onto the pin-39 node (6512).
static void cmdClkDrive(t_CPU *cpu, int argc, char **argv)
{
    if (argc >= 2)
    {
        if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }
        if (!ensureHeld(cpu)) return;
        uint32_t mA = (uint32_t) strtoul(argv[1], NULL, 0);
        bool fast = (argc >= 3) && (strcasecmp(argv[2], "fast") == 0);
        if (!M6502CPU_setClockDrive(mA, fast)) { shPuts("Not applicable: 6512 mode with the firmware clock copy only.\r\n"); return; }
    }
    uint32_t mA; bool fast; M6502CPU_getClockDrive(&mA, &fast);
    shPrintf("Copy pad drive (GPIO29 -> pin-39 node): %lu mA, %s slew.\r\n", (unsigned long) mA, fast ? "FAST" : "slow");
}

// pin39probe : what is on the socket's pin-39 node from the host's side? Park our copy drive, then
// read the pad under the pico's weak pull-down, pull-up and no pull. 6512 mode, held.
static void cmdPin39Probe(t_CPU *cpu, int argc, char **argv)
{
    (void) argc; (void) argv;
    if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }
    if (!ensureHeld(cpu)) return;
    if (!M6502CPU_clockCopyPark()) { shPuts("Not applicable: 6512 mode with the firmware clock copy only.\r\n"); return; }
    uint32_t d = 0, u = 0, n = 0;
    M6502CPU_pin39Probe(&d, &u, &n);
    M6502CPU_clockCopyResume();
    shPrintf("pin 39 node (copy parked): reads 1 in %lu/64 with pull-DOWN, %lu/64 with pull-UP, %lu/64 with no pull.\r\n",
             (unsigned long) d, (unsigned long) u, (unsigned long) n);
    if (d == 0 && u == 64)       shPuts("  -> follows our pull both ways: nothing of the host's drives or biases pin 39 (N/C or a bare CMOS input).\r\n");
    else if (d == 64 && u == 64) shPuts("  -> pulled high by the host side (a pull-up or TTL input is wired to pin 39).\r\n");
    else if (d == 0 && u == 0)   shPuts("  -> held low by the host side (grounded or driven low).\r\n");
    else                         shPuts("  -> toggling: something on the host drives pin 39 (a clock?).\r\n");
}

// bustrace <addr> [byte] [sig] : logic-analyser view of one physical write (if byte given) and read of
// <addr>, issued from Core 0 with the emulation held, from two lock-step 1-bit samplers at ~6ns: the
// host clock on pin 37 and one chosen signal `sig` - copy (the PHI2 copy on CLK2_IN, default), rnw, dbe,
// sync, d0..d7. Strips are 3 samples per char (~18ns): '-' high, '_' low, 'x' an edge inside the char.
// Built to see what a 6512 host (Master 128) does on a 1MHz-bus cycle and where our signals sit in it.
static inline int btBit(const uint32_t *buf, uint32_t i) { return ((int) ((buf[i >> 5] >> (i & 31u)) & 1u)); }
static void btStrip2(const char *name, const uint32_t *buf, uint32_t nSamples, uint32_t from, uint32_t len, uint32_t dec)
{
    char line[200]; uint32_t p = 0;
    for (uint32_t i = from; i + dec <= from + len && i + dec <= nSamples && p < sizeof(line) - 1; i += dec)
    {
        int ones = 0;
        for (uint32_t k = 0; k < dec; k++) ones += btBit(buf, i + k);
        line[p++] = (ones == (int) dec) ? '-' : (ones == 0) ? '_' : 'x';
    }
    line[p] = 0;
    shPrintf("  %-5s %s\r\n", name, line);
}
static void btWindow2(const char *title, const uint32_t *a, const uint32_t *b, const char *nameB, uint32_t nSamples, uint32_t from, uint32_t len, uint32_t ps, const char *nameA)
{
    if (from >= nSamples) { shPrintf("%s: outside the capture.\r\n", title); return; }
    if (from + len > nSamples) len = nSamples - from;
    uint32_t dec = 3;                                                 // samples per char
    uint32_t perChar = dec * ps;                                      // ps per char
    uint32_t chunk = (1300000u / perChar) * dec;                      // ~1.3us of strip per block
    shPrintf("%s - %lu samples from #%lu (%lu ns/char; ruler '|' 500ns '.' 100ns)\r\n", title, (unsigned long) len, (unsigned long) from, (unsigned long) (perChar / 1000u));
    for (uint32_t c0 = 0; c0 < len; c0 += chunk)
    {
        uint32_t cl = (len - c0 < chunk) ? len - c0 : chunk;
        char line[200]; uint32_t p = 0;
        for (uint32_t i = c0; i + dec <= c0 + cl && p < sizeof(line) - 1; i += dec)
        {
            uint32_t tps = i * ps;                                    // ps from window start
            uint32_t tpsN = (i + dec) * ps;
            line[p++] = ((tps / 500000u) != (tpsN / 500000u) || i == 0) ? '|' : (((tps / 100000u) != (tpsN / 100000u)) ? '.' : ' ');
        }
        line[p] = 0;
        shPrintf("  +%-4lu %s\r\n", (unsigned long) ((c0 * ps) / 1000000u), line);
        btStrip2(nameA, a, nSamples, from + c0, cl, dec);
        btStrip2(nameB, b, nSamples, from + c0, cl, dec);
    }
    shPuts("  edges (ns from window start):");
    int col = 0;
    for (uint32_t i = from + 1; i < from + len; i++)
    {
        int ea = btBit(a, i) ^ btBit(a, i - 1), eb = btBit(b, i) ^ btBit(b, i - 1);
        if (!ea && !eb) continue;
        uint32_t ns = ((i - from) * ps) / 1000u;
        if (ea) shPrintf(" %lu:%s%c", (unsigned long) ns, nameA, btBit(a, i) ? '/' : '\\');
        if (eb) shPrintf(" %lu:%s%c", (unsigned long) ns, nameB, btBit(b, i) ? '/' : '\\');
        if (++col % 10 == 0) shPuts("\r\n   ");
    }
    shPuts("\r\n");
}
static void cmdBusTrace(t_CPU *cpu, int argc, char **argv)
{
    static const struct { const char *name; uint pin; } sigs[] = {
        {"copy", M6502_PIN_CLK2_IN}, {"rnw", M6502_PIN_RNW}, {"dbe", M6502_PIN_DBE}, {"sync", M6502_PIN_SYNC}, {"rdy", M6502_PIN_RDY},
        {"gclk", M6502_PIN_CLK1_IN},
        {"d0", M6502_DATA_PIN_0}, {"d1", M6502_DATA_PIN_1}, {"d2", M6502_DATA_PIN_2}, {"d3", M6502_DATA_PIN_3},
        {"d4", M6502_DATA_PIN_4}, {"d5", M6502_DATA_PIN_5}, {"d6", M6502_DATA_PIN_6}, {"d7", M6502_DATA_PIN_7},
    };
    if (!cpu) { shPuts("CPU not initialised.\r\n"); return; }
    if (argc < 2) { shPuts("Usage: bustrace <addr> [byte] [sigA] [sigB]  sig = phi2|copy|gclk|rnw|dbe|sync|rdy|d0..d7 (one name = B; two = A then B)   (hold first; byte = write it before the read)\r\n"); return; }
    if (!ensureHeld(cpu)) return;
    uint16_t addr = (uint16_t) parseAddr(argv[1]);
    int wrByte = -1; int sig = 0; int sigA = -1; int nSig = 0;
    for (int i = 2; i < argc; i++)
    {
        bool named = false;
        for (unsigned k = 0; k < sizeof(sigs) / sizeof(sigs[0]); k++)
            if (strcasecmp(argv[i], sigs[k].name) == 0 || (strcasecmp(argv[i], "phi2") == 0 && k == 0 && (named = true, sigA = -2, false)))
            {
                if (nSig == 0) sig = (int) k; else { sigA = sig; sig = (int) k; }   // two names: first = A, second = B
                nSig++; named = true;
            }
        if (!named && strcasecmp(argv[i], "phi2") == 0) { if (nSig == 0) sigA = -2; nSig++; named = true; }
        if (!named) wrByte = (int) (strtoul(argv[i], NULL, 0) & 0xFF);
    }
    if (sigA == -2) sigA = -1;                                        // "phi2" named first: channel A stays the host clock
    uint32_t words = 2048u;                                           // x2 channels = 16KB, 65536 samples = ~400us
    uint32_t *bufA = (uint32_t *) malloc(words * sizeof(uint32_t));
    uint32_t *bufB = (uint32_t *) malloc(words * sizeof(uint32_t));
    if (!bufA || !bufB) { free(bufA); free(bufB); shPuts("malloc failed.\r\n"); return; }
    uint32_t posW = 0, posR = 0; uint8_t rd = 0;
    uint32_t ps = M6502CPU_busTrace((t_M6502CPU *) cpu, addr, wrByte, sigs[sig].pin, bufA, bufB, words, &posW, &posR, &rd, (sigA >= 0) ? sigs[sigA].pin : 0u);
    const char *nameA = (sigA >= 0) ? sigs[sigA].name : "PHI2";
    if (!ps) { free(bufA); free(bufB); shPuts("bustrace: could not arm the samplers (PIO 2 room / DMA channels).\r\n"); return; }
    uint32_t nSamples = words * 32u;
    shPrintf("bustrace %04X: %lu samples @ %lu ps per channel; A = %s, B = %s; write %sissued at ~#%lu, read issued at ~#%lu -> %02X",
             addr, (unsigned long) nSamples, (unsigned long) ps, nameA, sigs[sig].name, wrByte >= 0 ? "" : "(none) ", (unsigned long) posW, (unsigned long) posR, rd);
    if (M6502CPU_traceStalled()) shPrintf("  ** RXSTALL seen at DMA word %ld of %lu **", (long) M6502CPU_traceStallAt(), (unsigned long) words);
    shPuts("\r\n");
    uint32_t per100 = 100000u / ps;
    uint32_t winLen = 26u * per100;                                   // 2.6us (two strip blocks)
    // Drive strobes: when either channel is SYNC, list its low pulses (start since issue, width) so the
    // drives are located even when a window misses them.
    {
        const uint32_t *sb = (sigA >= 0 && strcmp(sigs[sigA].name, "sync") == 0) ? bufA : (strcmp(sigs[sig].name, "sync") == 0) ? bufB : NULL;
        if (sb)
        {
            shPuts("  SYNC pulses (ns from issue: width):");
            int n = 0; uint32_t i = 1;
            while (i < nSamples && n < 24)
            {
                if (!btBit(sb, i) && btBit(sb, i - 1))
                {
                    uint32_t j = i; while (j < nSamples && !btBit(sb, j)) j++;
                    shPrintf(" %lu:%lu", (unsigned long) ((i * ps) / 1000u), (unsigned long) (((j - i) * ps) / 1000u));
                    n++; i = j;
                }
                i++;
            }
            if (!n) shPuts(" none");
            shPuts("\r\n");
        }
    }
    if (wrByte >= 0)
    {
        // Anchor the write window on the issue marker (32-sample resolution); with `rnw` chosen as B,
        // refine to 500ns before the first R/W low.
        uint32_t from = posW;                                         // from the issue; the write lands 1-3.5us later
        if (sig == 1)
        {
            uint32_t i = posW;
            while (i < nSamples && btBit(bufB, i)) i++;
            if (i < nSamples) from = (i > 10u * per100) ? i - 10u * per100 : 0;   // 1us of clock before R/W drops
            shPrintf("  R/W low at sample #%lu (%lu ns after the write was issued)\r\n", (unsigned long) i, (unsigned long) (((i - posW) * ps) / 1000u));
        }
        btWindow2("WRITE (from issue)", bufA, bufB, sigs[sig].name, nSamples, from, (sig == 1) ? winLen : 2u * winLen, ps, nameA);
    }
    btWindow2("READ (from issue)", bufA, bufB, sigs[sig].name, nSamples, posR, 2u * winLen, ps, nameA);   // 5.2us from the issue
    free(bufA); free(bufB);
}

// busprobe <addr> [count] : read one physical address `count` times (default 256) and report the
// distinct byte values seen plus, per data line, how many reads saw it as 1. A clean bus returns a
// single value with each bit at 0 or count; an intermittent line (the D6/D7 read-timing fault) shows
// more than one distinct value and a bit count somewhere in between - pinpointing WHICH lines and
// whether it is a stuck bit (always 0/always 1 but wrong) or a timing flicker (in between).
static void cmdBusProbe(t_CPU *cpu, int argc, char **argv)
{
    if (argc < 2) { shPuts("Usage: busprobe <addr> [count]\r\n"); return; }
    uint16_t addr  = (uint16_t) strtoul(argv[1], NULL, 0);
    int      count = (argc >= 3) ? (int) strtoul(argv[2], NULL, 0) : 256;
    if (count < 1) count = 1;
    if (count > 100000) count = 100000;

    if (!gpio_get(cpuOps->resetPin)) { shPuts("Host in reset (/RES low) - cannot probe.\r\n"); return; }

    bool autoHeld = false;
    if (!cpu->hold)
    {
        cpu->hold = true;
        int timeout = 3000;
        while (!cpu->holdAck && timeout > 0) { sleep_ms(1); timeout--; }
        if (cpu->holdAck) autoHeld = true;
        else { cpu->hold = false; shPuts("CPU hold timeout.\r\n"); return; }
    }

    uint32_t bitOnes[8] = {0};
    uint8_t  seen[16];
    uint32_t seenCnt[16];
    int      nSeen = 0;
    uint8_t  first = 0;
    for (int i = 0; i < count; i++)
    {
        uint8_t b = cpuOps->readPhysicalMem(cpu, addr);
        if (i == 0) first = b;
        for (int bit = 0; bit < 8; bit++) if (b & (1u << bit)) bitOnes[bit]++;
        int j;
        for (j = 0; j < nSeen; j++) if (seen[j] == b) { seenCnt[j]++; break; }
        if (j == nSeen && nSeen < 16) { seen[nSeen] = b; seenCnt[nSeen] = 1; nSeen++; }
    }

    if (autoHeld) cpu->hold = false;

    shPrintf("busprobe $%04X x%d (settle=%u): first=$%02X, %d distinct value(s)%s\r\n",
             addr, count, g_dbgReadSettle, first, nSeen, nSeen > 1 ? "  <-- UNSTABLE" : "");
    for (int j = 0; j < nSeen; j++)
        shPrintf("    $%02X : %lu\r\n", seen[j], (unsigned long) seenCnt[j]);
    shPuts("    line:");
    for (int bit = 7; bit >= 0; bit--) shPrintf("  D%d", bit);
    shPuts("\r\n    ones:");
    for (int bit = 7; bit >= 0; bit--) shPrintf(" %3lu", (unsigned long) bitOnes[bit]);
    shPuts("\r\n    flag:");
    for (int bit = 7; bit >= 0; bit--)
        shPrintf("  %c ", (bitOnes[bit] == 0 || bitOnes[bit] == (uint32_t) count) ? '.' : '?');
    shPuts("   (? = bit flickered across reads)\r\n");
}

// busverify <addr> <len> [passes] : READ a physical range repeatedly (no writes, so safe on ROM) and
// report (a) bytes that change between read passes - a non-deterministic/flaky read - and (b) bytes
// where the opcode-fetch path disagrees with the data-read path. Unlike busprobe (which hammers ONE
// address and so never exercises an address-bus transition), this walks sequential addresses with full
// bus swings, reproducing the stress that real execution and 'dm' create but busprobe cannot see. This
// is the tool to tune 'readsettle' against: sweep settle and watch both counts fall to zero.
static void cmdBusVerify(t_CPU *cpu, int argc, char **argv)
{
    if (argc < 3) { shPuts("Usage: busverify <addr> <len> [passes]\r\n"); return; }
    uint16_t addr   = (uint16_t) strtoul(argv[1], NULL, 0);
    uint32_t len    = (uint32_t) strtoul(argv[2], NULL, 0);
    int      passes = (argc >= 4) ? (int) strtoul(argv[3], NULL, 0) : 8;
    if (len == 0) len = 1;
    if (len > 0x4000) len = 0x4000;
    if (passes < 2) passes = 2;
    if (passes > 10000) passes = 10000;

    if (!gpio_get(cpuOps->resetPin)) { shPuts("Host in reset (/RES low) - cannot probe.\r\n"); return; }

    uint8_t *ref = (uint8_t *) malloc(len);
    if (!ref) { shPuts("malloc failed.\r\n"); return; }

    bool autoHeld = false;
    if (!cpu->hold)
    {
        cpu->hold = true;
        int timeout = 3000;
        while (!cpu->holdAck && timeout > 0) { sleep_ms(1); timeout--; }
        if (cpu->holdAck) autoHeld = true;
        else { cpu->hold = false; free(ref); shPuts("CPU hold timeout.\r\n"); return; }
    }

    // Pass 0 establishes the reference image via the data-read path.
    for (uint32_t i = 0; i < len; i++)
    {
        ref[i] = cpuOps->readPhysicalMem(cpu, (uint16_t)(addr + i));
        if ((i & 0x3FF) == 0) watchdog_update();
    }

    uint32_t flakyHits = 0;
    uint16_t firstFlaky[8]; uint8_t firstFlakyRef[8], firstFlakyGot[8]; int nFlaky = 0;
    for (int p = 1; p < passes; p++)
    {
        for (uint32_t i = 0; i < len; i++)
        {
            uint8_t b = cpuOps->readPhysicalMem(cpu, (uint16_t)(addr + i));
            if (b != ref[i])
            {
                flakyHits++;
                if (nFlaky < 8)
                {
                    firstFlaky[nFlaky]    = (uint16_t)(addr + i);
                    firstFlakyRef[nFlaky] = ref[i];
                    firstFlakyGot[nFlaky] = b;
                    nFlaky++;
                }
            }
            if ((i & 0x3FF) == 0) watchdog_update();
        }
    }

    // One fetch pass: does the opcode-fetch sampling phase agree with the data-read phase?
    uint32_t phaseDiff = 0;
    uint16_t firstPhase[8]; uint8_t firstPhaseR[8], firstPhaseF[8]; int nPhase = 0;
    for (uint32_t i = 0; i < len; i++)
    {
        uint8_t f = cpuOps->fetchPhysicalMem(cpu, (uint16_t)(addr + i));
        if (f != ref[i])
        {
            phaseDiff++;
            if (nPhase < 8)
            {
                firstPhase[nPhase]  = (uint16_t)(addr + i);
                firstPhaseR[nPhase] = ref[i];
                firstPhaseF[nPhase] = f;
                nPhase++;
            }
        }
        if ((i & 0x3FF) == 0) watchdog_update();
    }

    if (autoHeld) cpu->hold = false;
    free(ref);

    shPrintf("busverify $%04X +%lu, %d read passes (phase=%s settle=%u):\r\n",
             addr, (unsigned long) len, passes,
             g_dbgReadPhase == 2 ? "LATCH" : g_dbgReadPhase ? "HIGH" : "low", g_dbgReadSettle);
    shPrintf("  read non-determinism : %lu differing read(s) vs pass-0 reference%s\r\n",
             (unsigned long) flakyHits, flakyHits ? "  <-- FLAKY" : "  (stable)");
    for (int j = 0; j < nFlaky; j++)
        shPrintf("      $%04X: ref=$%02X got=$%02X (%02X flipped)\r\n",
                 firstFlaky[j], firstFlakyRef[j], firstFlakyGot[j],
                 (uint8_t)(firstFlakyRef[j] ^ firstFlakyGot[j]));
    shPrintf("  fetch vs read        : %lu byte(s) where opcode-fetch != data-read%s\r\n",
             (unsigned long) phaseDiff, phaseDiff ? "  <-- PHASE MISMATCH" : "  (agree)");
    for (int j = 0; j < nPhase; j++)
        shPrintf("      $%04X: read=$%02X fetch=$%02X (%02X differ)\r\n",
                 firstPhase[j], firstPhaseR[j], firstPhaseF[j],
                 (uint8_t)(firstPhaseR[j] ^ firstPhaseF[j]));
}

// bustest [loops] : LA characterisation of the buffered bus. With the CPU held, drives KNOWN patterns
// directly on the data/address GPIO while stepping a matrix of R/W direction, PHI2-phase-locked drive
// and OE_CLK states. Capture D0-D2 / A0-A2 / PHI2 / R-W with the LA: each section is announced by
// holding its number on A0-A2 for 128 PHI2 cycles (data idle, R/W high) before its pattern runs for
// 1024 cycles. Decode:
//   1: R/W HIGH (read direction), D0-D2 driven $7 constant  - does outbound data pass with DIR=B->A?
//   2: R/W LOW  (write direction), D toggles $7/$0 every 8 PHI2 cycles - the '245 CE window shape is
//      visible directly against PHI2 inside each 8-cycle drive block.
//   3: R/W LOW, D=$7 during PHI2 HIGH only ($0 in low)      - phase-locked drive, active phase.
//   4: R/W LOW, D=$7 during PHI2 LOW only                   - phase-locked drive, inactive phase.
//   5: R/W LOW, D=$7 constant, OE_CLK 32 cycles asserted / 32 released - PHI1/PHI2 die at the socket
//      when released; does the data path follow OE_CLK too?
//   6: R/W HIGH, A0-A2 walks 1..7 one step per PHI2 cycle   - address '244 path timing.
// All pin functions are restored to their PIO owners afterwards. Pin numbers mirror M6502.pio:
// A0-A2=GPIO0-2, D0-D7=GPIO16-23, RNW=24, OE_CLK=27 (active low), CLK2_IN=29.
static void cmdBusTest(t_CPU *cpu, int argc, char **argv)
{
    if (!cpu || !cpu->hold || !cpu->holdAck) { shPuts("CPU must be held first (use 'hold').\r\n"); return; }
    int loops = (argc >= 2) ? (int) strtoul(argv[1], NULL, 0) : 100;
    if (loops < 1) loops = 1;
    if (loops > 2000) loops = 2000;

    const uint dataBase = 16, rnwPin = 24, oeClkPin = 27, clk2Pin = 29;
    bool oeClkWas = gpio_get(oeClkPin);   // pad readback of the driven level (0 = asserted, 6502 mode)

    // Take direct SIO control: D0-D7, A0-A2, RNW. (A3-A15 stay with the PIO.)
    for (uint i = 0; i < 8; i++) { gpio_set_function(dataBase + i, GPIO_FUNC_SIO); gpio_set_dir(dataBase + i, GPIO_IN); }
    for (uint i = 0; i < 3; i++) { gpio_set_function(i, GPIO_FUNC_SIO); gpio_set_dir(i, GPIO_OUT); }
    gpio_set_function(rnwPin, GPIO_FUNC_SIO); gpio_set_dir(rnwPin, GPIO_OUT); gpio_put(rnwPin, 1);

    #define BT_WAIT(lvl) do { while (gpio_get(clk2Pin) != (lvl)) tight_loop_contents(); } while (0)
    #define BT_CYCLE()   do { BT_WAIT(0); BT_WAIT(1); } while (0)   // advance one PHI2 cycle (to a rise)
    #define BT_MARK(n)   do { gpio_put(0, (n) & 1); gpio_put(1, ((n) >> 1) & 1); gpio_put(2, ((n) >> 2) & 1); } while (0)
    #define BT_DDRIVE(v) do { for (uint b = 0; b < 8; b++) { gpio_put(dataBase + b, ((v) >> b) & 1); gpio_set_dir(dataBase + b, GPIO_OUT); } } while (0)
    #define BT_DIDLE()   do { for (uint b = 0; b < 8; b++) gpio_set_dir(dataBase + b, GPIO_IN); } while (0)

    shPrintf("bustest: %d loop(s), 6 sections (marker on A0-A2, 128-cycle preamble + 1024-cycle body)\r\n", loops);
    shPrintf("  DBE input reads %d, OE_CLK currently %s\r\n", gpio_get(28), oeClkWas ? "RELEASED(1)" : "ASSERTED(0)");

    for (int lp = 0; lp < loops; lp++)
    {
        for (int sec = 1; sec <= 6; sec++)
        {
            // Preamble: marker on A0-A2, data idle, R/W high, OE_CLK asserted (normal 6502 mode).
            BT_DIDLE(); gpio_put(rnwPin, 1); gpio_put(oeClkPin, 0); BT_MARK(sec);
            for (int c = 0; c < 128; c++) BT_CYCLE();

            switch (sec)
            {
                case 1:     // read direction, constant outbound drive
                    gpio_put(rnwPin, 1); BT_DDRIVE(0x07);
                    for (int c = 0; c < 1024; c++) BT_CYCLE();
                    break;
                case 2:     // write direction, slow toggle - shows the CE window against PHI2
                    gpio_put(rnwPin, 0);
                    for (int c = 0; c < 1024; c++) { BT_DDRIVE(((c >> 3) & 1) ? 0x07 : 0x00); BT_CYCLE(); }
                    break;
                case 3:     // write direction, drive $7 in the HIGH phase only
                    gpio_put(rnwPin, 0);
                    for (int c = 0; c < 1024; c++) { BT_WAIT(0); BT_DDRIVE(0x00); BT_WAIT(1); BT_DDRIVE(0x07); }
                    break;
                case 4:     // write direction, drive $7 in the LOW phase only
                    gpio_put(rnwPin, 0);
                    for (int c = 0; c < 1024; c++) { BT_WAIT(0); BT_DDRIVE(0x07); BT_WAIT(1); BT_DDRIVE(0x00); }
                    break;
                case 5:     // write direction, constant drive, OE_CLK 32 cycles on / 32 off.
                    // MUST be time-paced: releasing OE_CLK kills PHI2 at the socket, and CLK2_IN
                    // (which BT_CYCLE polls) is the SOCKET-side return - edge-pacing here hung the
                    // first run for 16.8s until the watchdog fired (BUSTEST1.kvdat).
                    gpio_put(rnwPin, 0); BT_DDRIVE(0x07);
                    for (int c = 0; c < 1024; c++) { gpio_put(oeClkPin, ((c >> 5) & 1) ? 1 : 0); busy_wait_us(1); }
                    gpio_put(oeClkPin, 0);
                    break;
                case 6:     // read direction, address walk on A0-A2
                    BT_DIDLE(); gpio_put(rnwPin, 1);
                    for (int c = 0; c < 1024; c++) { BT_MARK((c % 7) + 1); BT_CYCLE(); }
                    break;
            }
            BT_DIDLE();
            watchdog_update();
        }
    }

    // Restore: data pins back to PIO0 as inputs, A0-A2 back to PIO0, RNW back to PIO1 (idle high),
    // OE_CLK back to its entry state.
    BT_DIDLE();
    for (uint i = 0; i < 8; i++) gpio_set_function(dataBase + i, GPIO_FUNC_PIO0);
    for (uint i = 0; i < 3; i++) gpio_set_function(i, GPIO_FUNC_PIO0);
    gpio_put(rnwPin, 1); gpio_set_function(rnwPin, GPIO_FUNC_PIO1);
    gpio_put(oeClkPin, oeClkWas ? 1 : 0);
    #undef BT_WAIT
    #undef BT_CYCLE
    #undef BT_MARK
    #undef BT_DDRIVE
    #undef BT_DIDLE
    shPuts("bustest complete - pins restored. Reset the host before resuming execution.\r\n");
}
#endif  // TARGET_CPU_M6502

// ---------------------------------------------------------------------------
// Command table
// ---------------------------------------------------------------------------
// 'ipcstat [clear]': RP2350<->ESP32 transaction timing per IPC opcode since the last clear. For each:
// calls (failures), average and worst round trip, then where the time went - SPI mutex wait, the SPI
// transfers, and the ESP32's service time, split into answers from its read cache and the rest (an SD
// card access). A driver's own wait (e.g. 'bbc mmc') minus the round trip is Core 0 queueing.
static void cmdIpcStat(t_CPU *cpu, int argc, char **argv)
{
    (void) cpu;
    static const char *opName[FSPI_STAT_OPS] = {
        "NOP", "RDS", "WRS", "RBURST", "WBURST", "RFILE", "WFILE", "INF",
        "RFD", "RQD", "RRF", "DIR", "MZFDIR", "op0D", "op0E", "op0F", "net/other" };
    if (argc >= 2 && strcasecmp(argv[1], "clear") == 0)
    {
        FSPI_statClear();
        shPuts("IPC timing cleared.\r\n");
        return;
    }
    shPuts("op         calls  fail   avg us   max us |  mutex   xfer | ESP32 cached n/avg  | ESP32 other n/avg/max\r\n");
    for (int i = 0; i < FSPI_STAT_OPS; i++)
    {
        const t_FspiStat *st = &g_fspiStat[i];
        if (st->calls == 0)
            continue;
        uint32_t other = st->svcN - st->cached;
        shPrintf("%-9s %6lu %5lu %8lu %8lu | %6lu %6lu | %6lu %7lu    | %6lu %7lu %8lu\r\n",
                 opName[i], (unsigned long) st->calls, (unsigned long) st->fails,
                 (unsigned long) (st->totUs / st->calls), (unsigned long) st->maxUs,
                 (unsigned long) (st->mtxUs / st->calls),
                 (unsigned long) (st->svcN ? st->xferUs / st->svcN : 0),
                 (unsigned long) st->cached, (unsigned long) (st->cached ? st->svcCachedUs / st->cached : 0),
                 (unsigned long) other, (unsigned long) (other ? st->svcUs / other : 0), (unsigned long) st->maxSvcUs);
    }
    shPuts("(us = microseconds; 'ESP32 cached' = served from the ESP32 read cache, 'other' = SD card access)\r\n");
}

// Crash-bisect switch: 'esppoll <on|off>' stops ALL periodic core-0 SPI traffic (NOP polls +
// INF sends) so a crash-with-SPI-quiesced separates trigger (the transactions) from venue
// (the code). Default on.
extern volatile uint8_t g_espPollEnable;   // defined in the model's main.c (non-DBGSH builds link it too).
static void cmdEspPoll(t_CPU *cpu, int argc, char **argv)
{
    (void) cpu;
    if (argc >= 2 && strcasecmp(argv[1], "off") == 0)
        g_espPollEnable = 0;
    else if (argc >= 2 && strcasecmp(argv[1], "on") == 0)
        g_espPollEnable = 1;
    shPrintf("ESP periodic polling: %s\r\n", g_espPollEnable ? "ON" : "OFF (SPI quiesced)");
}

static const t_DbgShCmd cmdTable[] =
{
    {"help",    "Show this help",                                cmdHelp},
    {"regs",    "Dump CPU registers",                           cmdRegs},
    {"dm",      "Dump memory: dm [p|f|v|r] <addr> [len]",        cmdDm},
    {"search",  "Search mem: search [p|v] <start> <end> <hex..>|\"text\"", cmdSearch},
    {"wm",      "Write memory: wm <addr> <byte..>|fill|test",   cmdWm},
    {"cmp",     "Compare: cmp [f] <phys> <virt> <len>",         cmdCmp},
    {"dis",     "Disassemble: dis [p|v] [addr] [count]",        cmdDis},
    {"disdesc", "Toggle mnemonic descriptions in disassembly",  cmdDisDesc},
    {"asm",     "Assemble: asm [addr] (interactive)",           cmdAsm},
    {"memmap",  "Dump SRAM bank pointers [block]",              cmdMemmap},
    {"memptr",  "Dump PSRAM memPtr table [addr]",               cmdMemptr},
#ifdef TARGET_CPU_Z80
    {"iomap",   "Show I/O port handlers [port]",                cmdIomap},
#endif
    {"set",     "Set register or map: set <reg|flags|memmap|...> <val>", cmdSet},
    {"status",  "System status overview",                       cmdStatus},
    {"cfgjson", "Stored (flash) config JSON: cfgjson [find <text>|all]", cmdCfgJson},
    {"ver",     "Firmware version and flash partition info",    cmdVer},
    {"drivers", "List active drivers",                          cmdDrivers},
    {"hold",    "Hold the CPU (pause emulation)",               cmdHold},
    {"release", "Release the CPU hold",                         cmdRelease},
    {"break",   "Halt CPU and show PC/instruction/registers",   cmdBreak},
    {"go",       "Continue execution (release hold)",            cmdGo},
    {"cont",     "Continue execution (alias for go)",            cmdGo},
    {"step",    "Step [n] instrs; 'step 0' = run until Ctrl-C (Space pauses)", cmdStep},
    {"next",    "Step OVER: run a CALL/RST/block-op and break on return (else single-step)", cmdNext},
    {"bp",      "Set breakpoint: bp <addr>",                    cmdBp},
    {"bc",      "Clear breakpoint: bc <n|*>",                   cmdBc},
    {"bl",      "List breakpoints",                             cmdBl},
    {"wm",      "Write memory: wm [p|v|r] <addr> <byte>|fill|test", cmdWm},
    {"copy",    "Copy mem: copy <pv|fp|vp> <src> <len> <dst>",  cmdCopy},
    {"memtest", "Test physical memory: memtest <addr> <len> [pat] [passes] | memtest decay <addr> <len> <pat> <secs>", cmdMemtest},
#ifdef TARGET_CPU_Z80
    {"in",      "Read I/O port: in <port>",                     cmdIn},
    {"out",     "Write I/O port: out <port> <byte>",            cmdOut},
#endif
    {"trace",   "Trace: on|off|dump|clear|rt|byte <args>",      cmdTrace},
    {"verify",  "Verify all fetches: verify <on|off>",          cmdVerify},
#ifdef TARGET_CPU_Z80
    {"fwait",   "Force M1 wait states: fwait <0-4>",           cmdFwait},
    {"iowait",  "Force IO wait states: iowait <0-8>",          cmdIOwait},
#endif
    {"corrupt", "Show fetch corruption log: corrupt [clear]",   cmdCorrupt},
    {"reset",   "Force CPU reset",                              cmdReset},
    {"ipl",     "IPL reset (BST via 8255 PC3)",                 cmdIpl},
    {"fdctrace","FDC trace: fdctrace <on|off|dump>",             cmdFdcTrace},
    {"mmutrace","Machine-specific trace dump (MMU/IO, etc.)",     cmdMachineTrace},
#ifdef TARGET_CPU_Z80
    {"intcount","Show interrupt ACK count and state",            cmdIntCount},
#endif
    {"psync",   "Sync phys->PSRAM: psync [start end]",          cmdPsync},
    {"qdtrace", "QD trace: qdtrace <on|off|dump>",              cmdQdTrace},
    {"qdprobe", "Probe real QD SIO signals: qdprobe [secs]",     cmdQdProbe},
    {"dskimage","Image floppy↔DSK/D88: dskimage read|write <file> [drive] [format|cyls heads spt secsize] [fm|mfm]", cmdDskImage},
#ifndef TARGET_CPU_M6809           // no PIO bus engine on the 6809 yet (design doc phase 5).
    {"piodbg",  "RP2350 PIO state machine diagnostics",          cmdPiodbg},
#endif
    {"load",    "Load file: load <p|v> <file> <addr> [len] [ofs]", cmdLoad},
    {"save",    "Save mem: save <p|pf|v> <file> <addr> <len>", cmdSaveFile},
    {"dir",     "List SD card directory: dir [path]",           cmdDir},
    {"echo",    "Toggle character echo [on|off]",               cmdEcho},
    {"esppoll", "ESP periodic SPI polling: esppoll <on|off> (crash bisect)", cmdEspPoll},
    {"ipcstat", "RP2350<->ESP32 request timing per opcode: ipcstat [clear]",      cmdIpcStat},
    {"hist",    "Show command history: hist [n]",               cmdHist},
    {"savehst", "Force-save history to ESP32 now",              cmdSaveHist},
    {"cpustat", "CPU retire rate: instr/s, emu-cyc/s, speed %% vs real host (call twice)", cmdCpuStat},
#ifndef BUILD_SIM
    {"pcprof",  "Core-1 PC sampling profiler: pcprof start|stop|[n] (top n code blocks)", cmdPcProf},
#endif
#ifdef TARGET_CPU_M6502
    {"busdiag", "Bus diag: busdiag [clk|watch [n]]",                     cmdBusdiag},
    {"busprobe","Repeat-read an addr, expose unstable data lines: busprobe <addr> [count]", cmdBusProbe},
    {"busverify","Re-read a range (ROM-safe), flag flaky reads + fetch/read mismatch: busverify <addr> <len> [passes]", cmdBusVerify},
    {"bustest", "LA bus characterisation: drive marked patterns vs R/W, PHI2 phase + OE_CLK: bustest [loops]", cmdBusTest},
    {"readsettle","Data-bus sample settle delay: readsettle <0-31>",     cmdReadSettle},
    {"psram",   "PSRAM arena map: the driver buffers and the free run",   cmdPsram},
    {"addrsetup","Fall-to-address-drive gap (tADS): addrsetup <0-31>",   cmdAddrSetup},
    {"phi2rise", "6512: PHI2 copy rise, ns after the host fall: phi2rise <0-240>", cmdPhi2Rise},
    {"wrorder",  "Write-drive order: wrorder <rw|addr>",               cmdWrOrder},
    {"rungdelay","First ladder rung poll delay: rungdelay <0-31>",     cmdRungDelay},
    {"latchbelt","Read-latch settle wait: latchbelt <on|off>",         cmdLatchBelt},
    {"latch6512","Select the read latch program: latch6512 [on|off]",  cmdLatch6512},
    {"latchage", "6512 read latch pass delay: latchage <0-31>",        cmdLatchAge},
    {"clkcap",   "Capture clock pulse widths: clkcap [words] [host|copy|phi1] [quiet] [psram|flash]", cmdClkCap},
    {"clkdrive", "Copy pad drive onto pin 39: clkdrive <2|4|8|12> [slow|fast]", cmdClkDrive},
    {"clkfly",   "6512 flywheel PHI2 copy: clkfly [on|off]",              cmdClkFly},
    {"dbedrive", "6512: RP2350 drives the DBE node high: dbedrive [on|off]", cmdDbeDrive},
    {"flyfall",  "6512 flywheel copy fall delay: flyfall <0-90 ns>",     cmdFlyFall},
    {"fetchecho","6512 Master: echo pico-served opcode fetches: fetchecho [on|off|auto]", cmdFetchEcho},
    {"pin39probe","Probe the pin-39 node with our pulls, copy parked",   cmdPin39Probe},
    {"bustrace", "LA view of a held write+read: bustrace <addr> [byte] [copy|rnw|dbe|sync|rdy|d0..d7]", cmdBusTrace},
    {"clklock",  "6512 clock follower edge lockout: clklock <0-230 ns>",  cmdClkLock},
    {"readphase","Data-bus sample phase: readphase <latch|hi|lo>",       cmdReadPhase},
    {"writestrobes","Write strobe count: writestrobes <1|2> (1 = vanilla 6502)", cmdWriteStrobes},
    {"iopark",  "I/O address parking: iopark <on|off> (necessity A/B test)",  cmdIoPark},
    {"buspipe", "Pipelined bus issue: buspipe <on|off> (1-cycle ops when timing allows)", cmdBusPipe},
    {"cpuprof", "Per-instruction time histogram by bus class (dumps + resets)", cmdCpuProf},
    {"wrtest", "LA write capture: wrtest [secs] [mode 0=wr,1=wr/rd] [addr] (default 8 $2000)", cmdWrTest},
    {"busstate","Dump live PIO bus-engine state (hang forensics)",           cmdBusState},
#ifdef INCLUDE_ACORN_DRIVERS
    {"bbc",     "BBC persona state; bbc mask <0|1>|socket <n> <0|1>|cmos [learn]|cmosdef|steer <on|off|mask: 1=$3000 win,2=$C000 win,4=shadow HAZEL too,8=LYNNE bus-only>|mmc [trace on|off|rescan|dir [path]|clear]|scsi [trace on|off|dump <drive> <sector>]|ramdisc [save]|jim|prn [flush|real|virtual]|rs423|ttx|virt [verify|dm <addr> [len]|speed <real|max>|iotiming <on|off>|timing <locked|free>]",  cmdBbc},
#endif
#ifdef INCLUDE_APPLE_DRIVERS
    {"aci",     "Apple I virtual cassette: aci [rew|next|sel <1-6>]",       cmdAci},
#endif
    {"pipetest","Core-1 mixed bus-op verification: pipetest <iters> (pipeline A/B)", cmdPipeTest},
#elif defined(TARGET_CPU_Z80)
    {"busdiag", "Bus diag: busdiag [wait|cycle|log [s n]|read|clk|pio]",  cmdBusdiag},
#endif
    {"dev",     "List devices; dev trace [on|off|clear|raw] logs I/O", cmdDev},
#ifdef TARGET_CPU_Z80
    {"stall",   "Z80 execution stall monitor: stall [reset]",      cmdStall},
#endif
    {"sig",     "Signals: sig | sig set <dev.pin> <0|1>",         cmdSig},
#ifdef TARGET_CPU_Z80
    {"dma",     "Z80 DMA: dma [id] [force]",                      cmdDma},
#endif
    {"ctc",     "Z80 CTC channel dump: ctc [id]",                 cmdCtc},
    {"pio",     "Z80 PIO port dump: pio [id]",                    cmdPio},
    {"ser",     "Serial devices: ser [id [tx <text>|rx]]",        cmdSer},
    {"rtc",     "Real time clock: rtc [id]",                      cmdRtc},
    {"prn",     "Printer port: prn [id [dump]]",                  cmdPrn},
};
static const int cmdTableSize = sizeof(cmdTable) / sizeof(cmdTable[0]);

// ---------------------------------------------------------------------------
// Command dispatch
// ---------------------------------------------------------------------------
// Single-letter aliases for the most common debugging commands.  These are
// resolved BEFORE prefix matching (the letters below are ambiguous prefixes,
// e.g. 's' could be step/search/set/status/save), so while tracing execution
// 'c'=continue and 's'=step always do the obvious thing.
static const struct { const char *shortName; const char *fullName; } cmdAliases[] =
{
    {"c", "cont"},      // continue
    {"s", "step"},      // step
    {"n", "next"},      // next (step over)
    {"g", "go"},        // go (same as cont)
    {"b", "break"},     // break (halt + show state)
    {"r", "regs"},      // dump registers
    {"h", "hold"},      // hold
};
static const int cmdAliasCount = (int)(sizeof(cmdAliases) / sizeof(cmdAliases[0]));

// Find the command table index for a full command name (-1 if not found).
static int findCmdByName(const char *name)
{
    for (int i = 0; i < cmdTableSize; i++)
        if (strcmp(name, cmdTable[i].name) == 0)
            return i;
    return -1;
}

static void dispatchCmd(t_CPU *cpu, char *line)
{
    char *argv[DBGSH_MAX_ARGS];
    int argc = tokenize(line, argv, DBGSH_MAX_ARGS);

    if (argc == 0)
        return;

    // Convert command name to lowercase for case-insensitive matching.
    for (char *p = argv[0]; *p; p++)
        *p = (char) tolower((unsigned char) *p);

    const char *name = argv[0];

    // 1) Exact full-name match always wins, so a fully-typed command is never
    //    rejected as an ambiguous prefix.
    int idx = findCmdByName(name);
    if (idx >= 0)
    {
        cmdTable[idx].handler(cpu, argc, argv);
        return;
    }

    // 2) Single-letter aliases for the common debugging commands.
    for (int i = 0; i < cmdAliasCount; i++)
    {
        if (strcmp(name, cmdAliases[i].shortName) == 0)
        {
            int t = findCmdByName(cmdAliases[i].fullName);
            if (t >= 0)
            {
                cmdTable[t].handler(cpu, argc, argv);
                return;
            }
        }
    }

    // 3) Unique-prefix match: accept the shortest typed prefix that uniquely
    //    identifies one command (so you only type the characters that
    //    differentiate it).  If it matches more than one, list the candidates.
    size_t len = strlen(name);
    int matchIdx = -1, matchCount = 0;
    for (int i = 0; i < cmdTableSize; i++)
    {
        if (strncmp(name, cmdTable[i].name, len) == 0)
        {
            matchIdx = i;
            matchCount++;
        }
    }

    if (matchCount == 1)
    {
        cmdTable[matchIdx].handler(cpu, argc, argv);
        return;
    }
    if (matchCount > 1)
    {
        shPrintf("Ambiguous command '%s' — matches:", name);
        for (int i = 0; i < cmdTableSize; i++)
            if (strncmp(name, cmdTable[i].name, len) == 0)
                shPrintf(" %s", cmdTable[i].name);
        shPuts("\r\n");
        return;
    }

    shPrintf("Unknown command: %s (type 'help' for commands)\r\n", name);
}

// ---------------------------------------------------------------------------
// Line editing helpers
// ---------------------------------------------------------------------------

// Redraw the line from the cursor position to the end, then reposition
// the terminal cursor back.  Used after insert/delete in the middle.
static void shRedrawFromCursor(void)
{
    int tail = shell.lineLen - shell.cursorPos;

    if (tail > 0)
        shWrite(&shell.lineBuf[shell.cursorPos], tail);
    // Clear any leftover character(s) beyond the new end of line.
    shPuts("\033[K");
    // Move cursor back to where it should be.
    if (tail > 0)
        shPrintf("\033[%dD", tail);
}

// Replace the entire line buffer with a new string and redraw.
static void shReplaceLine(const char *text, int len)
{
    // Move cursor to start of input (right after the prompt).
    if (shell.cursorPos > 0)
        shPrintf("\033[%dD", shell.cursorPos);
    // Clear from here to end of line.
    shPuts("\033[K");
    // Install the new content.
    if (len >= DBGSH_LINE_MAX)
        len = DBGSH_LINE_MAX - 1;
    memcpy(shell.lineBuf, text, len);
    shell.lineBuf[len] = '\0';
    shell.lineLen = len;
    shell.cursorPos = len;
    // Display it.
    shWrite(shell.lineBuf, len);
}

// Clear the visible line and reset the buffer.
static void shClearLine(void)
{
    if (shell.cursorPos > 0)
        shPrintf("\033[%dD", shell.cursorPos);
    shPuts("\033[K");
    shell.lineLen = 0;
    shell.cursorPos = 0;
}

// ---------------------------------------------------------------------------
// History helpers
// ---------------------------------------------------------------------------

// Push the current lineBuf into the history ring buffer.
static void histPush(void)
{
    if (shell.lineLen == 0)
        return;
    // Don't duplicate the most recent entry.
    if (shell.histCount > 0)
    {
        int prev = (shell.histHead - 1 + DBGSH_HIST_SIZE) % DBGSH_HIST_SIZE;
        if (strcmp(shell.history[prev], shell.lineBuf) == 0)
            return;
    }
    memcpy(shell.history[shell.histHead], shell.lineBuf, shell.lineLen + 1);
    shell.histHead = (shell.histHead + 1) % DBGSH_HIST_SIZE;
    if (shell.histCount < DBGSH_HIST_SIZE)
        shell.histCount++;
    shell.histDirty = true;
}

// Navigate history.  direction: -1 = older (Up), +1 = newer (Down).
static void histNavigate(int direction)
{
    if (shell.histCount == 0)
        return;

    if (direction < 0)
    {
        // Going older.
        if (shell.histIdx < 0)
        {
            // First press — save current line.
            memcpy(shell.saveBuf, shell.lineBuf, shell.lineLen + 1);
            shell.saveLen = shell.lineLen;
            shell.histIdx = 0;
        }
        else if (shell.histIdx < shell.histCount - 1)
        {
            shell.histIdx++;
        }
        else
        {
            return;  // Already at oldest.
        }
    }
    else
    {
        // Going newer.
        if (shell.histIdx < 0)
            return;  // Not browsing.
        shell.histIdx--;
    }

    if (shell.histIdx < 0)
    {
        // Returned past newest — restore saved line.
        shReplaceLine(shell.saveBuf, shell.saveLen);
    }
    else
    {
        // Show the history entry.  histIdx=0 is the most recent.
        int slot = (shell.histHead - 1 - shell.histIdx + DBGSH_HIST_SIZE) % DBGSH_HIST_SIZE;
        int len = (int) strlen(shell.history[slot]);
        shReplaceLine(shell.history[slot], len);
    }
}

// ---------------------------------------------------------------------------
// Escape sequence actions
// ---------------------------------------------------------------------------

static void handleCsiKey(int param, char finalByte)
{
    switch (finalByte)
    {
        case 'A':  // Up arrow — older history.
            histNavigate(-1);
            break;

        case 'B':  // Down arrow — newer history.
            histNavigate(+1);
            break;

        case 'C':  // Right arrow — move cursor right.
            if (shell.cursorPos < shell.lineLen)
            {
                shell.cursorPos++;
                shPuts("\033[C");
            }
            break;

        case 'D':  // Left arrow — move cursor left.
            if (shell.cursorPos > 0)
            {
                shell.cursorPos--;
                shPuts("\033[D");
            }
            break;

        case 'H':  // Home.
            if (shell.cursorPos > 0)
            {
                shPrintf("\033[%dD", shell.cursorPos);
                shell.cursorPos = 0;
            }
            break;

        case 'F':  // End.
            if (shell.cursorPos < shell.lineLen)
            {
                shPrintf("\033[%dC", shell.lineLen - shell.cursorPos);
                shell.cursorPos = shell.lineLen;
            }
            break;

        case '~':  // Extended key with numeric parameter.
            if (param == 3)
            {
                // Delete key — delete character under cursor.
                if (shell.cursorPos < shell.lineLen)
                {
                    memmove(&shell.lineBuf[shell.cursorPos],
                            &shell.lineBuf[shell.cursorPos + 1],
                            shell.lineLen - shell.cursorPos - 1);
                    shell.lineLen--;
                    shell.lineBuf[shell.lineLen] = '\0';
                    if (shell.echoEnabled)
                        shRedrawFromCursor();
                }
            }
            else if (param == 1)
            {
                // Home (alternate).
                if (shell.cursorPos > 0)
                {
                    shPrintf("\033[%dD", shell.cursorPos);
                    shell.cursorPos = 0;
                }
            }
            else if (param == 4)
            {
                // End (alternate).
                if (shell.cursorPos < shell.lineLen)
                {
                    shPrintf("\033[%dC", shell.lineLen - shell.cursorPos);
                    shell.cursorPos = shell.lineLen;
                }
            }
            break;

        default:
            break;
    }
}

// ---------------------------------------------------------------------------
// Persistent history — auto-save / restore
// ---------------------------------------------------------------------------

// Save history ring buffer to ESP32 SD card.  Non-blocking from the caller's
// perspective — the SPI transfer itself is synchronous but fast (<1 ms for 2 KB).
static void histSave(void)
{
    if (shell.histCount == 0)
        return;

    // Build text: one line per entry, terminated by \n.
    // Max size: DBGSH_HIST_SIZE * (DBGSH_LINE_MAX + 1).
    char *buf = s_histStore;                      // PSRAM arena (see s_shellPtr).
    int pos = 0;
    int start = (shell.histHead - shell.histCount + DBGSH_HIST_SIZE) % DBGSH_HIST_SIZE;
    for (int i = 0; i < shell.histCount; i++)
    {
        int slot = (start + i) % DBGSH_HIST_SIZE;
        int len = (int) strlen(shell.history[slot]);
        memcpy(&buf[pos], shell.history[slot], len);
        pos += len;
        buf[pos++] = '\n';
    }

    ESP_writeFile(DBGSH_HIST_FILE, (uint8_t *) buf, pos);
    shell.histDirty = false;
}

// Restore history ring buffer from ESP32 SD card.  Called once during early
// polling when SPI is available.  If the file doesn't exist, silently skips.
static void histRestore(void)
{
    uint8_t *buf = NULL;
    int size = ESP_readFile(DBGSH_HIST_FILE, NULL, NULL, NULL, &buf, DBGSH_HIST_SIZE * (DBGSH_LINE_MAX + 1), false, 0);

    shell.histRestored = true;

    if (size <= 0 || buf == NULL)
    {
        if (buf) free(buf);
        return;
    }

    // Parse lines and populate the ring buffer.
    shell.histHead = 0;
    shell.histCount = 0;
    int lineStart = 0;
    for (int i = 0; i <= size; i++)
    {
        // Treat \n, \r, or end-of-buffer as line terminator.
        if (i == size || buf[i] == '\n' || buf[i] == '\r')
        {
            int lineLen = i - lineStart;
            if (lineLen > 0 && lineLen < DBGSH_LINE_MAX)
            {
                memcpy(shell.history[shell.histHead], &buf[lineStart], lineLen);
                shell.history[shell.histHead][lineLen] = '\0';
                shell.histHead = (shell.histHead + 1) % DBGSH_HIST_SIZE;
                if (shell.histCount < DBGSH_HIST_SIZE)
                    shell.histCount++;
            }
            // Skip consecutive \r\n.
            while (i + 1 <= size && (buf[i + 1] == '\n' || buf[i + 1] == '\r'))
                i++;
            lineStart = i + 1;
        }
    }

    free(buf);
    shell.histDirty = false;
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

static void dbgshShellReset(void)
{
    memset(&shell, 0, sizeof(shell));
    shell.echoEnabled = true;
    shell.promptPending = true;
    shell.connected = false;
    shell.histIdx = -1;
    shell.histDirty = false;
    shell.histRestored = false;
    shell.lastSaveMs = 0;
}

// The shell's PSRAM: taken from the arena once it exists (the persona's init resets it; generation 0 =
// not yet), re-taken after a persona re-init. False = nothing to run on (dormant / refused).
static bool dbgshEnsure(t_CPU *cpu)
{
#ifndef TARGET_CPU_M6502
    (void) cpu;
    return (true);                                // static buffers, initialised in dbgshInit.
#else
    uint32_t gen = PsramArena_Generation();
    if (gen == 0 || !cpu || !CPU_PSRAM(cpu))
        return (false);
    if (gen == s_arenaGen)
        return (s_shellPtr != NULL);
    s_arenaGen = gen;
    uint32_t offShell = 0;
    uint32_t offDir   = offShell + DBGSH_ALIGN4((uint32_t) sizeof(t_DbgShell));
    uint32_t offHist  = offDir + DBGSH_DIRBUF_SIZE;
    uint32_t offCcHi  = offHist + DBGSH_ALIGN4(DBGSH_HISTSTORE_SIZE);
    uint32_t offCcLo  = offCcHi + DBGSH_CC_BINS * (uint32_t) sizeof(uint32_t);
    uint32_t need     = offCcLo + DBGSH_CC_BINS * (uint32_t) sizeof(uint32_t);
    uint32_t at = PsramArena_Alloc(need, "debug shell");
    if (at == PSRAM_ARENA_FAIL)
    {
        s_shellPtr = NULL; s_shellRefused = 1;
        debugf("dbgsh: no PSRAM for the shell's %lu KB - the debug shell is off (free some arena)\n", (unsigned long) ((need + 1023u) / 1024u));
        return (false);
    }
    uint8_t *base = PSRAM_UNCACHED(&CPU_PSRAM(cpu)->RAM[at]);
    s_shellPtr  = (t_DbgShell *) (base + offShell);
    s_dirBuf    = (char *) (base + offDir);
    s_histStore = (char *) (base + offHist);
    s_ccHistHi  = (uint32_t *) (base + offCcHi);
    s_ccHistLo  = (uint32_t *) (base + offCcLo);
    s_shellRefused = 0;
    dbgshShellReset();
    return (true);
#endif
}

void dbgshInit(void)
{
#ifdef TARGET_CPU_M6502
    s_shellPtr = NULL; s_arenaGen = 0; s_shellRefused = 0;   // taken on the first poll (dbgshEnsure).
#else
    dbgshShellReset();
#endif
    g_disRead = disReadVirtual;
}

void __not_in_flash_func(dbgshPoll)(t_CPU *cpu)
{
#ifndef BUILD_SIM
    watchdog_hw->scratch[6] = 0xD0;   // dbgsh: poll entry (hang forensics).
#endif
    if (!dbgshEnsure(cpu))
        return;                        // the arena is not up yet (boot) or refused us.
    // One-time async restore of history from ESP32 SD card.
    // Deferred to here (not dbgshInit) because SPI/ESP is not ready at init time.
    // Non-blocking: if the file doesn't exist, ESP_readFile returns quickly.
    if (!shell.histRestored)
    {
        histRestore();
        shell.lastSaveMs = to_ms_since_boot(get_absolute_time());
    }

    // Periodic auto-save of dirty history (every DBGSH_SAVE_INTERVAL_MS).
    if (shell.histDirty)
    {
        uint32_t nowMs = to_ms_since_boot(get_absolute_time());
        if (nowMs - shell.lastSaveMs >= DBGSH_SAVE_INTERVAL_MS)
        {
            histSave();
            shell.lastSaveMs = nowMs;
        }
    }

    // Check connection state.
    bool nowConnected = tud_cdc_n_connected(DBGSH_CHANNEL);
    if (!nowConnected)
    {
        shell.connected = false;
        return;
    }

    // On fresh connect, print banner and prompt.
    if (!shell.connected)
    {
        shell.connected = true;
        shell.lineLen = 0;
        shell.cursorPos = 0;
        shell.promptPending = false;
        shell.escState = DBGSH_ESC_NONE;

        // Drain any stale data the host may have sent before the terminal opened.
        while (tud_cdc_n_available(DBGSH_CHANNEL))
        {
            uint8_t discard[64];
            tud_cdc_n_read(DBGSH_CHANNEL, discard, sizeof(discard));
        }

#ifdef TARGET_CPU_M6502
        shPuts("\r\n--- pico6502 Debug Shell ---\r\nType 'help' for commands.\r\n");
#elif defined(TARGET_CPU_M6809)
        shPuts("\r\n--- pico6809 Debug Shell ---\r\nType 'help' for commands.\r\n");
#else
        shPuts("\r\n--- picoZ80 Debug Shell ---\r\nType 'help' for commands.\r\n");
#endif
        shPuts(DBGSH_PROMPT);
        tud_cdc_n_write_flush(DBGSH_CHANNEL);
        tud_task();
        return;
    }

    // Check for asynchronous breakpoint hit (from 'go' with breakpoints active).
    if (cpu && cpu->dbgBpHit)
    {
        cpu->dbgBpHit = false;
        shPrintf("\r\n*** Breakpoint at %04X ***\r\n", cpu->dbgBpHitAddr);
        cmdRegs(cpu, 0, NULL);
        shell.promptPending = true;
    }

    // Print prompt if pending.
    if (shell.promptPending)
    {
        shPuts(DBGSH_PROMPT);
        shell.promptPending = false;
        tud_cdc_n_write_flush(DBGSH_CHANNEL);
    }

    // Read available characters.
    uint32_t avail = tud_cdc_n_available(DBGSH_CHANNEL);
    if (avail == 0)
        return;

    uint8_t buf[64];
    uint32_t toRead = avail < sizeof(buf) ? avail : sizeof(buf);
    uint32_t count = tud_cdc_n_read(DBGSH_CHANNEL, buf, toRead);

    for (uint32_t i = 0; i < count; i++)
    {
        uint8_t c = buf[i];

        // --- Escape sequence state machine ---
        if (shell.escState == DBGSH_ESC_ESC)
        {
            if (c == '[')
            {
                shell.escState = DBGSH_ESC_CSI;
                shell.escParam = 0;
            }
            else
            {
                // Not a CSI sequence — discard and reset.
                shell.escState = DBGSH_ESC_NONE;
            }
            continue;
        }
        if (shell.escState == DBGSH_ESC_CSI || shell.escState == DBGSH_ESC_PARAM)
        {
            if (c >= '0' && c <= '9')
            {
                shell.escParam = shell.escParam * 10 + (c - '0');
                shell.escState = DBGSH_ESC_PARAM;
                continue;
            }
            // Final byte of CSI sequence.
            if (shell.echoEnabled)
                handleCsiKey(shell.escParam, (char) c);
            shell.escState = DBGSH_ESC_NONE;
            continue;
        }

        // --- Normal input ---

        // ESC — begin escape sequence.
        if (c == 0x1B)
        {
            shell.escState = DBGSH_ESC_ESC;
            continue;
        }

        // Backspace / DEL — delete character before cursor.
        if (c == '\b' || c == 0x7F)
        {
            if (shell.cursorPos > 0)
            {
                memmove(&shell.lineBuf[shell.cursorPos - 1],
                        &shell.lineBuf[shell.cursorPos],
                        shell.lineLen - shell.cursorPos);
                shell.cursorPos--;
                shell.lineLen--;
                shell.lineBuf[shell.lineLen] = '\0';
                if (shell.echoEnabled)
                {
                    shPuts("\033[D");  // Move cursor back one.
                    shRedrawFromCursor();
                }
            }
            continue;
        }

        // Ctrl-A — Home (readline-style).
        if (c == 0x01)
        {
            if (shell.echoEnabled && shell.cursorPos > 0)
            {
                shPrintf("\033[%dD", shell.cursorPos);
            }
            shell.cursorPos = 0;
            continue;
        }

        // Ctrl-E — End (readline-style).
        if (c == 0x05)
        {
            if (shell.echoEnabled && shell.cursorPos < shell.lineLen)
            {
                shPrintf("\033[%dC", shell.lineLen - shell.cursorPos);
            }
            shell.cursorPos = shell.lineLen;
            continue;
        }

        // Ctrl-K — Kill to end of line.
        if (c == 0x0B)
        {
            if (shell.cursorPos < shell.lineLen)
            {
                shell.lineLen = shell.cursorPos;
                shell.lineBuf[shell.lineLen] = '\0';
                if (shell.echoEnabled)
                    shPuts("\033[K");
            }
            continue;
        }

        // Ctrl-C — cancel line.
        if (c == 0x03)
        {
            shell.lineLen = 0;
            shell.cursorPos = 0;
            shell.histIdx = -1;
            if (shell.echoEnabled)
                shPuts("^C\r\n");
            shell.promptPending = true;
            continue;
        }

        // Ctrl-U — clear line.
        if (c == 0x15)
        {
            if (shell.echoEnabled)
                shClearLine();
            else
            {
                shell.lineLen = 0;
                shell.cursorPos = 0;
            }
            continue;
        }

        // Enter — execute command.
        if (c == '\r' || c == '\n')
        {
            if (shell.echoEnabled)
                shPuts("\r\n");

            shell.lineBuf[shell.lineLen] = '\0';

            // Save to history and dispatch if non-empty.
            if (shell.lineLen > 0)
            {
                histPush();
                dispatchCmd(cpu, shell.lineBuf);
            }

            shell.lineLen = 0;
            shell.cursorPos = 0;
            shell.histIdx = -1;
            shell.promptPending = true;
            continue;
        }

        // Ignore other control characters.
        if (c < 0x20)
            continue;

        // Normal printable character — insert at cursor position.
        if (shell.lineLen < DBGSH_LINE_MAX - 1)
        {
            // Make room if inserting in the middle.
            if (shell.cursorPos < shell.lineLen)
            {
                memmove(&shell.lineBuf[shell.cursorPos + 1],
                        &shell.lineBuf[shell.cursorPos],
                        shell.lineLen - shell.cursorPos);
            }
            shell.lineBuf[shell.cursorPos] = (char) c;
            shell.lineLen++;
            shell.cursorPos++;
            shell.lineBuf[shell.lineLen] = '\0';

            if (shell.echoEnabled)
            {
                if (shell.cursorPos == shell.lineLen)
                {
                    // Appending at end — just write the character.
                    shWrite((const char *) &c, 1);
                }
                else
                {
                    // Inserted in middle — redraw the tail.
                    shWrite(&shell.lineBuf[shell.cursorPos - 1],
                            shell.lineLen - shell.cursorPos + 1);
                    // Move cursor back to the right spot.
                    int back = shell.lineLen - shell.cursorPos;
                    if (back > 0)
                        shPrintf("\033[%dD", back);
                }
            }
        }
    }
}

// ===========================================================================
// CPU operations table
// ===========================================================================
// Everything above this line is CPU-neutral: it reaches the register file, the instruction encoding
// and the handful of differently-named bus calls through cpuOps. Below, exactly one implementation
// is compiled — the shell is one binary serving one CPU, so the table is selected here rather than
// at run time, and the pointer is const so the compiler can see straight through it.
//
// Adding a third CPU means filling in a table like these; it should not mean editing the shell.
// ===========================================================================

#ifdef TARGET_CPU_Z80

// ---- Z80 ------------------------------------------------------------------

static uint16_t z80GetPC(t_CPU *cpu)              { return cpu->_Z80.pc.uint16_value; }
static void     z80SetPC(t_CPU *cpu, uint16_t pc) { cpu->_Z80.pc.uint16_value = pc; }
static uint8_t  z80GetFlags(t_CPU *cpu)           { return cpu->_Z80.af.uint8_values.at_0; }

static void z80RegsOneLine(t_CPU *cpu, char *buf, int bufLen)
{
    Z80 *z = &cpu->_Z80;
    snprintf(buf, bufLen, "AF=%04X BC=%04X DE=%04X HL=%04X SP=%04X",
             z->af.uint16_value, z->bc.uint16_value, z->de.uint16_value,
             z->hl.uint16_value, z->sp.uint16_value);
}

static int z80DisasmOneOp(t_CPU *cpu, uint16_t addr, t_CpuDisRead rd, char *buf, int bufLen)
{
    return z80DisasmOneRaw(cpu, addr, rd, buf, bufLen);
}

// Instruction length from the leading bytes. Only ever asked about instructions isCall() has
// already accepted, so the three call-like forms are all that need covering.
static int z80InstrLen(const uint8_t *b)
{
    if (b[0] == 0xCD || (b[0] & 0xC7) == 0xC4)                       // CALL nn / CALL cc,nn
        return 3;
    if ((b[0] & 0xC7) == 0xC7)                                       // RST n
        return 1;
    if (b[0] == 0xED && (b[1] & 0xF4) == 0xB0)                       // LDIR / CPIR / INIR / OTIR ...
        return 2;
    return 1;
}

// "Call-like" for step-over purposes: anything that will come back to the following address. The
// block-repeat instructions qualify because they re-execute in place until their counter expires,
// and stepping through 64K iterations one at a time is not useful.
static bool z80IsCall(const uint8_t *b)
{
    if (b[0] == 0xCD || (b[0] & 0xC7) == 0xC4)
        return true;
    if ((b[0] & 0xC7) == 0xC7)
        return true;
    if (b[0] == 0xED && (b[1] & 0xF4) == 0xB0)
        return true;
    return false;
}

static void z80RefreshDRAM(t_CPU *cpu)
{
    Z80CPU_refreshDRAM(cpu, true, 0, 0);
}

static const t_CpuOps z80Ops = {
    .name              = "Z80",
    .flagNames         = "SZYHXPNC",
    .hasIoSpace        = true,
    .hasM1Cycle        = true,
    .hasInterruptModes = true,

    .regsDump          = z80RegsDump,
    .regSet            = z80RegSet,
    .getPC             = z80GetPC,
    .setPC             = z80SetPC,
    .getFlags          = z80GetFlags,
    .regsOneLine       = z80RegsOneLine,

    .disasmOne         = z80DisasmOneOp,
    .mnemonicDesc      = z80MnemonicDesc,
    .asmOneLine        = z80AsmOneLine,
    .instrLen          = z80InstrLen,
    .isCall            = z80IsCall,

    .readPhysicalMem   = Z80CPU_readPhysicalMem,
    .writePhysicalMem  = Z80CPU_writePhysicalMem,
    .fetchPhysicalMem  = Z80CPU_fetchPhysicalMem,
    .readPhysicalIO    = Z80CPU_readPhysicalIO,
    .writePhysicalIO   = Z80CPU_writePhysicalIO,

    .refreshDRAM       = z80RefreshDRAM,
    .forceHostReset    = Z80CPU_ForceHostResetActive,
    .resetPin          = Z80_PIN_RESET,
};

const t_CpuOps *cpuOps = &z80Ops;

#elif defined(TARGET_CPU_M6502)

// ---- MOS 6502 / 6512 ------------------------------------------------------

static void m6502RegsDump(t_CPU *cpu)
{
    t_M6502 *m = &cpu->_M6502;
    char flagBuf[9];

    shPuts("\r\n--- 6502 Registers ---\r\n");
    shPrintf("  A=%02X  X=%02X  Y=%02X  S=%02X (stack $01%02X)  PC=%04X\r\n",
             m->a, m->x, m->y, m->s, m->s, m->pc);

    formatFlags(m->f, flagBuf);
    shPrintf("  P=%02X  Flags: %s\r\n", m->f, flagBuf);
    shPrintf("  IRQ=%d  NMI=%d  halted=%d  cycles=%lu\r\n",
             (int) m->irqLevel, (int) m->nmiEdge, (int) m->halted, (unsigned long) m->cycles);
}

static void m6502RegsOneLine(t_CPU *cpu, char *buf, int bufLen)
{
    t_M6502 *m = &cpu->_M6502;
    snprintf(buf, bufLen, "A=%02X X=%02X Y=%02X S=%02X P=%02X", m->a, m->x, m->y, m->s, m->f);
}

static uint16_t m6502GetPC(t_CPU *cpu)              { return cpu->_M6502.pc; }
static void     m6502SetPC(t_CPU *cpu, uint16_t pc) { cpu->_M6502.pc = pc; }
static uint8_t  m6502GetFlags(t_CPU *cpu)           { return cpu->_M6502.f; }

// 'set <reg> <value>' for the 6502. The 6502 has no register pairs and no shadow set, so this is
// simply the six architectural registers plus the flags string.
static bool m6502RegSet(t_CPU *cpu, const char *name, const char *valStr)
{
    t_M6502 *m = &cpu->_M6502;

    // "set flags NV-BDIZC" / "set flags --------" — a letter sets the bit, '-' clears it.
    if (strcasecmp(name, "flags") == 0 || strcasecmp(name, "p") == 0)
    {
        // A bare "set p <hex>" is treated as a numeric write; a mask of flag letters is treated
        // positionally. Anything containing a '-' or a letter that is not a hex digit is a mask.
        bool isMask = false;
        for (const char *s = valStr; *s; s++)
            if (*s == '-' || strchr("nvbdiNVBDI", *s))
                isMask = true;

        if (isMask)
        {
            char padded[9];
            int i = 0;
            for (; i < 8 && valStr[i]; i++)
                padded[i] = valStr[i];
            for (; i < 8; i++)
                padded[i] = '-';
            padded[8] = '\0';

            uint8_t f = 0;
            for (int b = 0; b < 8; b++)
                if (padded[b] != '-')
                    f |= (uint8_t) (1u << (7 - b));

            uint8_t old = m->f;
            m->f = f;
            {
                char nb[9], ob[9];
                formatFlags(f, nb);
                formatFlags(old, ob);
                shPrintf("P = %02X (%s), was %02X (%s)\r\n", f, nb, old, ob);
            }
            return true;
        }
    }

    uint32_t val = (uint32_t) strtoul(valStr, NULL, 16);

    struct { const char *n; uint8_t *r; } regs8[] = {
        {"a", &m->a}, {"x", &m->x}, {"y", &m->y}, {"s", &m->s}, {"sp", &m->s}, {"p", &m->f},
    };
    for (size_t i = 0; i < sizeof(regs8) / sizeof(regs8[0]); i++)
    {
        if (strcasecmp(name, regs8[i].n) == 0)
        {
            uint8_t old = *regs8[i].r;
            *regs8[i].r = (uint8_t) val;
            shPrintf("%s = %02X (was %02X)\r\n", regs8[i].n, (uint8_t) val, old);
            return true;
        }
    }

    if (strcasecmp(name, "pc") == 0)
    {
        uint16_t old = m->pc;
        m->pc = (uint16_t) val;
        shPrintf("PC = %04X (was %04X)\r\n", (uint16_t) val, old);
        return true;
    }

    return false;
}

// Adapter between the shell's read callback (which carries a t_CPU*) and M6502dis.c's, which takes
// an opaque context. M6502dis.c is deliberately free of any CPU-struct dependency so that the
// host-side test suite can exercise it, which is what makes this two-line shim necessary.
static t_CpuDisRead g_m6502DisRead;

static uint8_t m6502DisReadShim(void *ctx, uint16_t addr)
{
    return g_m6502DisRead((t_CPU *) ctx, addr);
}

static int m6502DisasmOneOp(t_CPU *cpu, uint16_t addr, t_CpuDisRead rd, char *buf, int bufLen)
{
    g_m6502DisRead = rd;
    return m6502DisasmOne(cpu, addr, m6502DisReadShim, buf, bufLen);
}

static int m6502InstrLenOp(const uint8_t *b) { return m6502InstrLen(b[0]); }
static bool m6502IsCallOp(const uint8_t *b)  { return m6502IsSubroutineCall(b[0]); }

// 6502 machines refresh their DRAM from the video circuitry (the Apple II and the BBC both steal
// alternate cycles for it), not from the CPU, so there is nothing for the debug shell to do while
// it holds the CPU. The Z80's /RFSH cycle has no counterpart here.
static void m6502RefreshDRAM(t_CPU *cpu)
{
    (void) cpu;
}

static const t_CpuOps m6502Ops = {
    .name              = "6502",
    // Bit 5 is physically unimplemented and reads as 1; it is shown as '-' because there is no
    // flag there to report.
    .flagNames         = "NV-BDIZC",
    .hasIoSpace        = false,   // Memory mapped; 'in', 'out' and 'iomap' do not apply.
    .hasM1Cycle        = false,   // SYNC marks the opcode fetch but no wait states are inserted.
    .hasInterruptModes = false,   // Fixed IRQ/NMI vectors, no interrupt mode or I register.

    .regsDump          = m6502RegsDump,
    .regSet            = m6502RegSet,
    .getPC             = m6502GetPC,
    .setPC             = m6502SetPC,
    .getFlags          = m6502GetFlags,
    .regsOneLine       = m6502RegsOneLine,

    .disasmOne         = m6502DisasmOneOp,
    .mnemonicDesc      = m6502MnemonicDesc,
    .asmOneLine        = m6502AsmOneLine,
    .instrLen          = m6502InstrLenOp,
    .isCall            = m6502IsCallOp,

    .readPhysicalMem   = M6502CPU_readPhysicalMem,
    .writePhysicalMem  = M6502CPU_writePhysicalMem,
    .fetchPhysicalMem  = M6502CPU_fetchPhysicalMem,
    .readPhysicalIO    = NULL,
    .writePhysicalIO   = NULL,

    .refreshDRAM       = m6502RefreshDRAM,
    .forceHostReset    = M6502CPU_ForceHostResetActive,
    .resetPin          = M6502_PIN_nRES,
};

const t_CpuOps *cpuOps = &m6502Ops;

#elif defined(TARGET_CPU_M6809)

// ---- Motorola MC6809 / Hitachi HD6309 -------------------------------------

static const char *m6809StateName(uint8_t st)
{
    static const char *names[] = { "run", "SYNC", "CWAI", "HALT", "TFM", "reset", "HCF", "run", "SYNC+HALT", "CWAI+HALT", "reset+HALT" };
    return (st < sizeof(names) / sizeof(names[0]) ? names[st] : "?");
}

static void m6809RegsDump(t_CPU *cpu)
{
    t_M6809 *m = &cpu->_M6809;
    char flagBuf[9];
    bool is6309 = (m->model == M6809_MODEL_HD6309);

    shPrintf("\r\n--- %s Registers ---\r\n", is6309 ? "6309" : "6809");
    shPrintf("  A=%02X  B=%02X  D=%04X  X=%04X  Y=%04X  U=%04X  S=%04X  PC=%04X  DP=%02X\r\n",
             m->a, m->b, m->d, m->x, m->y, m->u, m->s, m->pc, m->dp);
    if (is6309)
        shPrintf("  E=%02X  F=%02X  W=%04X  Q=%08lX  V=%04X  MD=%02X (%s mode%s)\r\n",
                 m->e, m->f, m->w, (unsigned long) m6809_getQ(m), m->v, m->md,
                 (m->md & M6309_MD_NATIVE) ? "native" : "emulation", (m->md & M6309_MD_FIRQALL) ? ", FIRQ stacks all" : "");
    formatFlags(m->cc, flagBuf);
    shPrintf("  CC=%02X  Flags: %s\r\n", m->cc, flagBuf);
    shPrintf("  state=%s  lines=%02X  busAck=%d  cycles=%lu  cputype=%s  bus=%s\r\n",
             m6809StateName(m->state), (unsigned) M6809CPU_linesPeek(cpu), (int) m->busAck, (unsigned long) m->cycles,
             M6809CPU_cpuTypeName(cpu->cpuType), cpu->virtualMode ? "virtual" : "physical");
    shPrintf("  shadow=%s hits=%lu fills=%lu mismatches=%lu invalidations=%lu\r\n",
             g_m6809ShadowMode == M6809_SHADOW_VERIFY ? "verify" : (g_m6809ShadowMode ? "on" : "off"),
             (unsigned long) g_m6809ShadowHits, (unsigned long) g_m6809ShadowFills, (unsigned long) g_m6809ShadowMismatch,
             (unsigned long) g_m6809ShadowInvals);
    #ifndef BUILD_SIM
    shPrintf("  bus: next-read spec %lu/%lu miss, dummies absorbed %lu, verified %lu, captures lost %lu, line waits %lu, "
             "timeouts %lu, skips %lu\r\n",
             (unsigned long) g_m6809BusSpecHit, (unsigned long) g_m6809BusSpecMiss, (unsigned long) g_m6809BusAbsorbed,
             (unsigned long) g_m6809BusVerified, (unsigned long) g_m6809BusCapLost, (unsigned long) g_m6809BusPostWaits,
             (unsigned long) g_m6809BusTimeouts, (unsigned long) g_m6809BusLatchSkips);
    #endif
}

static void m6809RegsOneLine(t_CPU *cpu, char *buf, int bufLen)
{
    t_M6809 *m = &cpu->_M6809;
    if (m->model == M6809_MODEL_HD6309)
        snprintf(buf, bufLen, "D=%04X W=%04X X=%04X Y=%04X U=%04X S=%04X DP=%02X CC=%02X", m->d, m->w, m->x, m->y, m->u, m->s, m->dp, m->cc);
    else
        snprintf(buf, bufLen, "D=%04X X=%04X Y=%04X U=%04X S=%04X DP=%02X CC=%02X", m->d, m->x, m->y, m->u, m->s, m->dp, m->cc);
}

static uint16_t m6809GetPC(t_CPU *cpu)              { return cpu->_M6809.pc; }
static void     m6809SetPC(t_CPU *cpu, uint16_t pc) { cpu->_M6809.pc = pc; }
static uint8_t  m6809GetFlags(t_CPU *cpu)           { return cpu->_M6809.cc; }

// 'set <reg> <value>': the 6809 register file, plus E F W Q V MD on a 6309, plus the CC mask form
// "set flags EFHINZVC" (a letter sets the bit, '-' clears it), as the 6502's P.
static bool m6809RegSet(t_CPU *cpu, const char *name, const char *valStr)
{
    t_M6809 *m = &cpu->_M6809;
    bool is6309 = (m->model == M6809_MODEL_HD6309);

    if (strcasecmp(name, "flags") == 0 || strcasecmp(name, "cc") == 0)
    {
        bool isMask = false;
        for (const char *s = valStr; *s; s++)
            if (*s == '-' || strchr("hinzvHINZV", *s))
                isMask = true;
        if (isMask)
        {
            uint8_t f = 0;
            for (int b = 0; b < 8 && valStr[b]; b++)
                if (valStr[b] != '-')
                    f |= (uint8_t) (1u << (7 - b));
            uint8_t old = m->cc;
            char nb[9], ob[9];
            m->cc = f;
            formatFlags(f, nb);
            formatFlags(old, ob);
            shPrintf("CC = %02X (%s), was %02X (%s)\r\n", f, nb, old, ob);
            return true;
        }
    }

    uint32_t val = (uint32_t) strtoul(valStr, NULL, 16);

    struct { const char *n; uint8_t *r; bool only6309; } regs8[] = {
        {"a", &m->a, false}, {"b", &m->b, false}, {"dp", &m->dp, false}, {"cc", &m->cc, false},
        {"e", &m->e, true},  {"f", &m->f, true},  {"md", &m->md, true},
    };
    for (size_t i = 0; i < sizeof(regs8) / sizeof(regs8[0]); i++)
    {
        if (strcasecmp(name, regs8[i].n) == 0 && (!regs8[i].only6309 || is6309))
        {
            uint8_t old = *regs8[i].r;
            *regs8[i].r = (uint8_t) val;
            shPrintf("%s = %02X (was %02X)\r\n", regs8[i].n, (uint8_t) val, old);
            return true;
        }
    }

    struct { const char *n; uint16_t *r; bool only6309; } regs16[] = {
        {"d", &m->d, false}, {"x", &m->x, false}, {"y", &m->y, false}, {"u", &m->u, false},
        {"s", &m->s, false}, {"sp", &m->s, false}, {"pc", &m->pc, false},
        {"w", &m->w, true},  {"v", &m->v, true},
    };
    for (size_t i = 0; i < sizeof(regs16) / sizeof(regs16[0]); i++)
    {
        if (strcasecmp(name, regs16[i].n) == 0 && (!regs16[i].only6309 || is6309))
        {
            uint16_t old = *regs16[i].r;
            *regs16[i].r = (uint16_t) val;
            shPrintf("%s = %04X (was %04X)\r\n", regs16[i].n, (uint16_t) val, old);
            return true;
        }
    }

    if (strcasecmp(name, "q") == 0 && is6309)
    {
        uint32_t old = m6809_getQ(m);
        m6809_setQ(m, val);
        shPrintf("q = %08lX (was %08lX)\r\n", (unsigned long) val, (unsigned long) old);
        return true;
    }
    return false;
}

// M6809dis.c takes an opaque context and a model; these shims adapt the shell's t_CPU-based read
// callback and pass the running core's model (g_m6809Model, set when the persona selects it).
static t_CpuDisRead g_m6809DisRead;

static uint8_t m6809DisReadShim(void *ctx, uint16_t addr)
{
    return g_m6809DisRead((t_CPU *) ctx, addr);
}

static int m6809DisasmOneOp(t_CPU *cpu, uint16_t addr, t_CpuDisRead rd, char *buf, int bufLen)
{
    g_m6809DisRead = rd;
    return m6809DisasmOne(cpu, addr, m6809DisReadShim, buf, bufLen, g_m6809Model);
}

static int  m6809AsmOneLineOp(const char *line, uint8_t *out, uint16_t curAddr) { return m6809AsmOneLine(line, out, curAddr, g_m6809Model); }
static int  m6809InstrLenOp(const uint8_t *b) { return m6809InstrLen(b, g_m6809Model); }
static bool m6809IsCallOp(const uint8_t *b)   { return m6809IsSubroutineCall(b, g_m6809Model); }

// The 6809 hosts refresh DRAM from their own circuitry (the Dragon's SAM does it in E-low), so there is
// nothing to do while the CPU is held.
static void m6809RefreshDRAM(t_CPU *cpu)
{
    (void) cpu;
}

static const t_CpuOps m6809Ops = {
    .name              = "6809",
    .flagNames         = "EFHINZVC",
    .hasIoSpace        = false,   // Memory mapped; 'in', 'out' and 'iomap' do not apply.
    .hasM1Cycle        = false,   // LIC marks the last cycle; no wait states are inserted.
    .hasInterruptModes = false,   // Fixed vectors (IRQ/FIRQ/NMI/SWIn), no interrupt modes.

    .regsDump          = m6809RegsDump,
    .regSet            = m6809RegSet,
    .getPC             = m6809GetPC,
    .setPC             = m6809SetPC,
    .getFlags          = m6809GetFlags,
    .regsOneLine       = m6809RegsOneLine,

    .disasmOne         = m6809DisasmOneOp,
    .mnemonicDesc      = m6809MnemonicDesc,
    .asmOneLine        = m6809AsmOneLineOp,
    .instrLen          = m6809InstrLenOp,
    .isCall            = m6809IsCallOp,

    .readPhysicalMem   = M6809CPU_readPhysicalMem,
    .writePhysicalMem  = M6809CPU_writePhysicalMem,
    .fetchPhysicalMem  = M6809CPU_fetchPhysicalMem,
    .readPhysicalIO    = NULL,
    .writePhysicalIO   = NULL,

    .refreshDRAM       = m6809RefreshDRAM,
    .forceHostReset    = M6809CPU_ForceHostResetActive,
    .resetPin          = M6809_PIN_nRESET,
};

const t_CpuOps *cpuOps = &m6809Ops;

#endif  // TARGET_CPU_M6502 / TARGET_CPU_M6809

#endif // INCLUDE_DBGSH
