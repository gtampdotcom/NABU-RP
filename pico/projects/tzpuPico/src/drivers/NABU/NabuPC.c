/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuPC.c
// Created:         Nov 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     Z80 CPU DRIVER - NABU Personal Computer Persona
//
//                  The NABU PC is a Z80A-based machine running at 3.58MHz. This driver virtualises
//                  the 64KB RAM, the IPL ROM and the ROM/RAM overlay switch in the control register
//                  (port 0x00 bit 0). The VDP, PSG, keyboard UART, printer and option cards pass
//                  through to the physical hardware; the HCCA network adapter can optionally be
//                  virtualised by the NabuHCCA interface. A physical RomWBW card (NabuRomWBW, PHYSICAL)
//                  replaces the memory map below with its own; the virtual card is not in the build.
//
//                  Memory map:
//                    0x0000-0x0FFF/0x1FFF: IPL ROM (4KB Rev A / 8KB Rev B, Ver 29) while control
//                                          bit 0 is 0, RAM once it is set. Writes always go to RAM.
//                    0x1000/0x2000-0xFFFF: RAM (always)
//
//                  Interrupts stay physical: the F9318 priority encoder drives /INT and puts the IM2
//                  vector on the bus during the acknowledge cycle (VDP, keyboard, HCCA TX, option
//                  cards). Only a virtual HCCA injects its receive interrupt in software.
//
//                  Supports physical driver, physical/virtual interface, and full virtual modes.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#include "Z80CPU.h"
#include "Z80.h"
#include <string.h>
#include <stdlib.h>
#include <pico/printf.h>
#include <pico/stdlib.h>
#include "pico/util/queue.h"
#include "hardware/xip_cache.h"
#include "intercore.h"
#include "drivers/NABU/NabuPC.h"
#include "drivers/NABU/NabuPace.h"
#include "drivers/NABU/NabuHCCA.h"
#include "drivers/NABU/NabuRomWBW.h"
#include "drivers/NABU/NabuMenu.h"

// ---------------------------------------------------------------------------
// Module state
// ---------------------------------------------------------------------------
static bool nabuIsPhysical = false;         // Driver-level physical mode.
static t_Z80CPU *nabuCpu = NULL;

// ---------------------------------------------------------------------------
// Interface function map (same pattern as Sharp MZ / Einstein drivers)
// ---------------------------------------------------------------------------
static t_NabuInterfaceFuncMap interfaceFuncMap[] = {
    {"NabuHCCA",   false, NabuHCCA_Init,   NabuHCCA_Reset,   NabuHCCA_PollCB,   NabuHCCA_TaskProcessor},
    {"NabuRomWBW", false, NabuRomWBW_Init, NabuRomWBW_Reset, NabuRomWBW_PollCB, NabuRomWBW_TaskProcessor},
    {"NabuMenu",   false, NabuMenu_Init,   NabuMenu_Reset,   NabuMenu_PollCB,   NabuMenu_TaskProcessor},
};
static const size_t interfaceFuncMapSize = sizeof(interfaceFuncMap) / sizeof(interfaceFuncMap[0]);

// ---------------------------------------------------------------------------
// IPL ROM overlay
//
// The IPL ROM is visible at 0x0000 while control register bit 0 is clear (it is cleared by reset).
// The IPL loads the boot segment from the network adapter to 0x140D, sets bit 0 and jumps to it,
// so with a 4KB IPL the RAM above 0x1000 must be live while the ROM is still in.
//
//   - membankPtr for the ROM blocks switches between the ROM bank (MEMBANK_TYPE_ROM) and the RAM
//     bank (MEMBANK_TYPE_RAM). Both fetchOpcode and readByte use membankPtr.
//   - A custom Z80 write callback redirects writes under the ROM to RAM bank 0, as the NABU's DRAM
//     always takes the write regardless of the overlay.
// ---------------------------------------------------------------------------
static bool romEnabled = true;
static bool overlayTaken = false;               // An interface owns the memory map (RomWBW card).
static uint16_t romSize = NABU_ROM_MIN_SIZE;   // 0x1000 or 0x2000, set from the image.
static uint16_t iplSize = NABU_ROM_MIN_SIZE;   // romSize of the IPL, while another ROM is in.
static uint8_t romBank = NABU_ROM_BANK;        // Bank the overlay shows.
static uint8_t controlReg = 0x00;              // Shadow of the write-only control register.
static int romToggleCount = 0;                 // Count ROM overlay changes (for debug shell).

// The motherboard's RAM in use (NabuPC_RealRam).
#define NABU_REAL_REFRESH 3                     // A refresh cycle every so many opcodes: R goes through all 128 rows.
static bool     ramReal = false, ramKeep = false;
static uint16_t ramKeepAt;
static bool     ramRefreshOn;                   // As config.json had it.
static uint16_t ramRefreshN;

static void __func_in_RAM(nabuMapRom)(t_Z80CPU *cpu, bool enable)
{
    uint8_t memType = enable ? MEMBANK_TYPE_ROM : ramReal ? MEMBANK_TYPE_PHYSICAL : MEMBANK_TYPE_RAM;
    uint8_t bank    = enable ? romBank : NABU_RAM_BANK;
    for (int blk = 0; blk < (romSize / MEMORY_BLOCK_SIZE); blk++)
    {
        cpu->_membankPtr[blk] = ((uint32_t)memType << 24)
                              | ((uint32_t)bank << 16)
                              | (uint16_t)(blk * MEMORY_BLOCK_SIZE);
    }
}

// Custom Z80 write callback: writes under the ROM go to RAM. When the ROM is mapped the membankPtr
// points at the ROM bank which silently drops writes, so pre-write RAM bank 0 here, then let
// Z80CPU_writeByte handle the bus cycle servicing.
static Z80Read  ramSavedRead;
static uint32_t ramBad, ramReads;

static void __attribute__((noinline)) ramWrong(t_Z80CPU *cpu, uint16_t address, uint8_t got, uint8_t want)
{
    uint32_t n = ++ramBad;
    static uint32_t high;                               // Those that are not in page 0.
    if (n == 1)
        high = 0;
    if (address >= 0x100 ? ++high > 40 && (high & (high - 1)) != 0 : n > 24 && (n & (n - 1)) != 0)
        return;                                         // The first ones, then fewer and fewer.
    uint8_t a = Z80CPU_readPhysicalMem(cpu, address), b = Z80CPU_readPhysicalMem(cpu, address);
    debugf("NabuPC: RAM wrong %lu in %lu reads: %04X is %02X for %02X, again %02X %02X, pc %04X, r %02X\r\n", (unsigned long)n,
           (unsigned long)ramReads, address, got, want, a, b, cpu->_Z80.pc.uint16_value, cpu->_Z80.r);
}

static uint8_t __func_in_RAM(NabuPC_readByte)(void *context, uint16_t address)
{
    t_Z80CPU *cpu   = (t_Z80CPU *)context;
    uint8_t   value = ramSavedRead(context, address);
    if ((cpu->_membankPtr[address / MEMORY_BLOCK_SIZE] >> 24) & MEMBANK_TYPE_PHYSICAL)
    {
        uint8_t want = cpu->_z80PSRAM->RAM[NABU_RAM_BANK * MEMORY_PAGE_SIZE + address];
        ramReads++;
        if (value != want)
            ramWrong(cpu, address, value, want);
    }
    return value;
}

static void __func_in_RAM(NabuPC_writeByte)(void *context, uint16_t address, uint8_t value)
{
    if (ramReal)                                        // For NabuPC_readByte.
        ((t_Z80CPU *)context)->_z80PSRAM->RAM[NABU_RAM_BANK * MEMORY_PAGE_SIZE + address] = value;
    if (romEnabled && address < romSize)
    {
        t_Z80CPU *cpu = (t_Z80CPU *)context;
        if (ramReal)
            Z80CPU_writePhysicalMem(cpu, address, value);
        else
            cpu->_z80PSRAM->RAM[NABU_RAM_BANK * MEMORY_PAGE_SIZE + address] = value;
    }
    Z80CPU_writeByte(context, address, value);
}

bool NabuPC_OwnsRom(void)
{
    return !nabuIsPhysical && !overlayTaken;
}

void NabuPC_SetRom(t_Z80CPU *cpu, uint8_t bank, uint16_t size)
{
    if (!NabuPC_OwnsRom())
        return;
    nabuMapRom(cpu, false);                             // All of the old one, the new may be smaller.
    romBank = bank;
    romSize = size ? size : iplSize;
    if (romEnabled)
        nabuMapRom(cpu, true);
}

// The RAM from 1000h as the firmware finds it, to the log. A byte that is wrong is read twice more: right then, the
// read was wrong (or the bus), not the byte.
static uint8_t ramWant(int pass, uint32_t a)
{
    static const uint8_t pat[4] = {0x00, 0xFF, 0x55, 0xAA};
    return pass < 4 ? pat[pass] : (uint8_t)(a ^ (a >> 8) ^ (pass == 5 ? 0xA5 : 0));
}

bool NabuPC_RealRam(t_Z80CPU *cpu, uint16_t keep, bool check)
{
    if (!NabuPC_OwnsRom())
        return false;
    ramReal      = ramKeep = true;
    ramKeepAt    = (uint16_t)(keep & ~(MEMORY_BLOCK_SIZE - 1));
    ramRefreshOn = cpu->refreshEnable;
    ramRefreshN  = cpu->refreshInterval;
    cpu->refreshInterval = NABU_REAL_REFRESH;
    cpu->refreshCounter  = 0;
    cpu->refreshEnable   = true;
    Z80CPU_refreshRead   = true;
#ifndef NABU_HOST
    Z80CPU_fetchTail     = 1;                           // Without it each refresh wipes the byte it points at.
    Z80CPU_writeTail     = 1;
#endif
    for (int blk = romEnabled ? romSize / MEMORY_BLOCK_SIZE : 0; blk < MEMORY_PAGE_BLOCKS; blk++)
    {
        uint16_t addr = (uint16_t)(blk * MEMORY_BLOCK_SIZE);
        if (addr != ramKeepAt)
            cpu->_membankPtr[blk] = ((uint32_t)MEMBANK_TYPE_PHYSICAL << 24) | addr;
    }
    Z80CPU_writePhysicalIO(cpu, NABU_IO_CONTROL, controlReg | NABU_CTRL_ROMSEL);
    debugf("NabuPC: the NABU's own RAM\r\n");
    if (check)
    {
        ramBad = ramReads = 0;
        ramSavedRead    = cpu->_Z80.read;
        cpu->_Z80.read  = (Z80Read)NabuPC_readByte;
        cpu->_Z80.write = (Z80Write)NabuPC_writeByte;
    }
    return true;
}

// A card that has its own memory (RomWBW): all of it physical, the IPL overlay gone, until a reset. All but the
// block the code that asked runs from, until the card's MMU is first written (NABU_CARD_MMU_x): before that it
// shows its ROM, the whole 64K, and has no RAM, so its code runs from the ROM.
#define NABU_CARD_MMU_FIRST 0x78
#define NABU_CARD_MMU_LAST  0x7C
static bool     physBoot = false;
static uint16_t physKeep;
static uint8_t  NabuPC_IO_CardMmu(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);

static void nabuPhysIO(t_Z80CPU *cpu, bool on)
{
    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
        if ((idx & 0xFF) >= NABU_CARD_MMU_FIRST && (idx & 0xFF) <= NABU_CARD_MMU_LAST)
            cpu->_z80PSRAM->ioPtr[idx] = on ? (t_MemoryFunc)NabuPC_IO_CardMmu : NULL;
}

static uint8_t __func_in_RAM(NabuPC_IO_CardMmu)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (read)
        return Z80CPU_readPhysicalIO(cpu, addr);
    if (physBoot && physKeep != 0xFFFF)
    {
        cpu->_membankPtr[physKeep / MEMORY_BLOCK_SIZE] = ((uint32_t)MEMBANK_TYPE_PHYSICAL << 24) | physKeep;
        physKeep = 0xFFFF;
        nabuPhysIO(cpu, false);
        __dsb();
        xip_cache_clean_all();
    }
    Z80CPU_writePhysicalIO(cpu, addr, data);
    return data;
}

bool NabuPC_BootPhysical(t_Z80CPU *cpu, uint16_t keep)
{
    if (nabuIsPhysical || overlayTaken)
        return false;
    physBoot     = true;
    overlayTaken = true;
    romEnabled   = false;
    physKeep     = (uint16_t)(keep & ~(MEMORY_BLOCK_SIZE - 1));
    cpu->_Z80.write = (Z80Write)Z80CPU_writeByte;
    for (int blk = 0; blk < MEMORY_PAGE_BLOCKS; blk++)
    {
        uint16_t addr = (uint16_t)(blk * MEMORY_BLOCK_SIZE);
        if (addr != physKeep)
            cpu->_membankPtr[blk] = ((uint32_t)MEMBANK_TYPE_PHYSICAL << 24) | addr;
        else
            cpu->_membankPtr[blk] = ((uint32_t)MEMBANK_TYPE_RAM << 24) | ((uint32_t)NABU_RAM_BANK << 16) | addr;
    }
    nabuPhysIO(cpu, true);
    __dsb();
    xip_cache_clean_all();
    return true;
}

bool NabuPC_TakeMemory(t_Z80CPU *cpu)
{
    if (nabuIsPhysical)
        return false;
    overlayTaken = true;
    romEnabled = false;
    cpu->_Z80.write = (Z80Write)Z80CPU_writeByte;
    return true;
}

// ---------------------------------------------------------------------------
// Control register (port 0x00, write only).
//
// The write is shadowed for the ROM overlay and always forwarded so the LEDs, printer strobe and
// video select on the motherboard follow the program.
// ---------------------------------------------------------------------------
static uint8_t __func_in_RAM(NabuPC_IO_Control)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (read)
        return Z80CPU_readPhysicalIO(cpu, addr);

    // The NABU's own RAM: its own ROM never over it (an 8K one would be, above our 4K one).
    Z80CPU_writePhysicalIO(cpu, addr, (NabuMenu_SaverOn ? data | NABU_CTRL_VIDEO : data) | (ramReal ? NABU_CTRL_ROMSEL : 0));

    if (ramKeep)                                        // Nobody runs from there any more.
    {
        ramKeep = false;
        cpu->_membankPtr[ramKeepAt / MEMORY_BLOCK_SIZE] = ((uint32_t)MEMBANK_TYPE_PHYSICAL << 24) | ramKeepAt;
    }
    bool newRomEnabled = (data & NABU_CTRL_ROMSEL) == 0;
    controlReg = data;
    if (!overlayTaken && newRomEnabled != romEnabled)
    {
        romEnabled = newRomEnabled;
        romToggleCount++;
        nabuMapRom(cpu, romEnabled);
    }
    return data;
}

// ---------------------------------------------------------------------------
// VDP I/O pass-through with inter-access timing enforcement.
//
// In virtual mode, instruction fetches from PSRAM produce no physical bus activity, so consecutive
// VDP accesses can be far closer together than on a real Z80. The TMS9918A needs ~2us between CPU
// accesses (up to ~8us in Graphics II during active display); on the NABU the Z80's own fetch cycles
// provide that gap. Forward the access, then hold off for NABU_VDP_WAIT_CYCLES host clocks.
// ---------------------------------------------------------------------------
static uint8_t vdpReg[8], vdpFirst;
static bool    vdpSecond;                               // The control port's second byte is next.
static uint16_t vdpAddr;                                 // VRAM's, for the next byte (the MSX's menu puts it back).
static bool     vdpRead;

uint8_t NabuPC_VDPReg(int reg)
{
    return vdpReg[reg & 7];
}

void NabuPC_VDPState(uint16_t *addr, bool *read, bool *second, uint8_t *first)
{
    *addr   = vdpAddr;
    *read   = vdpRead;
    *second = vdpSecond;
    *first  = vdpFirst;
}

// The Z80's speed: NabuPace.h. The PC build's Z80 is MAME's, with the right one.
static t_NabuPace pace = { .on = true, .fresh = true };

void NabuPC_RealSpeed(bool on)
{
    pace.on    = on;
    pace.fresh = true;
    debugf("NabuPC: Z80 %s\r\n", on ? "at 3.58 MHz" : "as fast as it goes");
}

#ifndef NABU_HOST
static Z80Read paceSavedFetch, paceSavedNop;

static inline void nabuPace(t_Z80CPU *cpu)
{
    if (pace.on && NabuPace_Wait(&pace, g_z80CycleCount + (uint32_t)cpu->_Z80.cycles, timer_hw->timerawl << 8))
        while ((int32_t)(pace.due - (timer_hw->timerawl << 8)) > 0)
            tight_loop_contents();
}

static uint8_t __func_in_RAM(NabuPC_fetchOpcode)(void *context, uint16_t address)
{
    t_Z80CPU *cpu = (t_Z80CPU *)context;
    nabuPace(cpu);
    if (Z80CPU_fetchTail == 4 && ++cpu->refreshCounter >= NABU_REAL_REFRESH)
    {
        cpu->refreshCounter = 0;
        Z80CPU_readPhysicalMem(cpu, (uint16_t)(0x8000 | cpu->_Z80.r));
    }
    return paceSavedFetch(context, address);
}

// While halted.
static uint8_t __func_in_RAM(NabuPC_nop)(void *context, uint16_t address)
{
    nabuPace((t_Z80CPU *)context);
    return paceSavedNop(context, address);
}

static void nabuPaceInstall(t_Z80CPU *cpu)
{
    if (cpu->_Z80.fetch_opcode == (Z80Read)NabuPC_fetchOpcode)
        return;
    paceSavedFetch         = cpu->_Z80.fetch_opcode;
    paceSavedNop           = cpu->_Z80.nop;
    cpu->_Z80.fetch_opcode = (Z80Read)NabuPC_fetchOpcode;
    cpu->_Z80.nop          = (Z80Read)NabuPC_nop;
}
#endif

static uint8_t __func_in_RAM(nabuVdp)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data, bool wait)
{
    uint8_t result;

    if (read || !(addr & 1))
    {
        vdpSecond = false;
        if (!(addr & 1))
            vdpAddr = (uint16_t)((vdpAddr + 1) & 0x3FFF);
    }
    else if (vdpSecond)
    {
        vdpSecond = false;
        if ((data & 0xC0) == 0x80)
            vdpReg[data & 7] = vdpFirst;
        else if (!(data & 0x80))
        {
            vdpAddr = (uint16_t)(((data & 0x3F) << 8) | vdpFirst);
            vdpRead = !(data & 0x40);
        }
    }
    else
    {
        vdpSecond = true;
        vdpFirst  = data;
    }
    if (read)
    {
        result = Z80CPU_readPhysicalIO(cpu, addr);
    }
    else
    {
        Z80CPU_writePhysicalIO(cpu, addr, data);
        result = data;
    }
    if (!wait)
        return result;

#ifdef NABU_HOST
    NabuHost_WaitClocks(NABU_VDP_WAIT_CYCLES);          // PC build: mame/picoz80fw.c
#else
    // CLK is on GPIO 35 -> gpio_hi_in bit 3.
    const volatile uint32_t *hi_in = &((sio_hw_t *)0xd0000000)->gpio_hi_in;
    for (int i = 0; i < NABU_VDP_WAIT_CYCLES; i++)
    {
        while (!(*hi_in & (1u << 3))) tight_loop_contents();
        while ( (*hi_in & (1u << 3))) tight_loop_contents();
    }
#endif

    return result;
}

// The Z80's (ioPtr), and the firmware's.
static uint8_t __func_in_RAM(NabuPC_IO_VDP)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    return nabuVdp(cpu, read, addr, data, true);
}

uint8_t __func_in_RAM(NabuPC_VDP)(t_Z80CPU *cpu, bool read, uint16_t port, uint8_t data)
{
    return nabuVdp(cpu, read, port, data, true);
}

// The same without the TMS9918A's gap: an F18A or PICO9918 takes the bus's pace (the firmware's drivers write it so).
uint8_t __func_in_RAM(NabuPC_VDPFast)(t_Z80CPU *cpu, bool read, uint16_t port, uint8_t data)
{
    return nabuVdp(cpu, read, port, data, false);
}

// ---------------------------------------------------------------------------
// ROM image setup (virtual mode).
//
// Preferred source is a driver-level "rom" file, which the config loader has already copied into
// FlashRAM, so it is available synchronously and its size picks the overlay size. Without one the
// physical IPL is mirrored: the ROM is switched in, then a write/read-back at 0x1FFF tells a 4KB
// IPL (RAM shows through above 0x1000) from an 8KB one.
// ---------------------------------------------------------------------------
// A byte of the motherboard's: until two reads in a row are the same, for a slow chip.
static uint8_t romByte(t_Z80CPU *cpu, uint16_t addr, uint32_t *odd)
{
    uint8_t a = Z80CPU_readPhysicalMem(cpu, addr);
    for (int n = 0; n < 8; n++)
    {
        uint8_t b = Z80CPU_readPhysicalMem(cpu, addr);
        if (a == b)
            return a;
        a = b;
        (*odd)++;
    }
    return a;
}

// 4KB or 8KB? Writes always reach DRAM, reads come from the ROM where it is decoded.
static uint16_t romProbe(t_Z80CPU *cpu)
{
    uint8_t orig = Z80CPU_readPhysicalMem(cpu, NABU_ROM_MAX_SIZE - 1);
    uint8_t inv  = (uint8_t)~orig;
    Z80CPU_writePhysicalMem(cpu, NABU_ROM_MAX_SIZE - 1, inv);
    uint8_t back = Z80CPU_readPhysicalMem(cpu, NABU_ROM_MAX_SIZE - 1);
    Z80CPU_writePhysicalMem(cpu, NABU_ROM_MAX_SIZE - 1, orig);
    return back == inv ? NABU_ROM_MIN_SIZE : NABU_ROM_MAX_SIZE;
}

// NABU's ROMs, by the sum of their first 4KB: that says the size too. romProbe() asks the motherboard's RAM, which nothing
// else here needs: where it does not answer, a 4KB ROM seemed to have 8KB, over the RAM that NABU's code has at 1000h.
static const char *romKnown(const uint8_t *rom, uint16_t *size, uint32_t *sum)
{
    static const struct { uint16_t sum, size; const char *name; } roms[] = {
        {0x3CD9, NABU_ROM_MIN_SIZE, "Rev A"}, {0xE694, NABU_ROM_MIN_SIZE, "14"}, {0xE4E4, NABU_ROM_MIN_SIZE, "14p"},
        {0xEB93, NABU_ROM_MIN_SIZE, "17"}, {0xDF1A, NABU_ROM_MAX_SIZE, "Rev B"}, {0xD10F, NABU_ROM_MAX_SIZE, "29"}};
    *sum = 0;
    for (int i = 0; i < NABU_ROM_MIN_SIZE; i++)
        *sum += rom[i];
    *sum &= 0xFFFF;
    for (size_t i = 0; i < sizeof(roms) / sizeof(roms[0]); i++)
        if (roms[i].sum == *sum)
        {
            *size = roms[i].size;
            return roms[i].name;
        }
    // One that somebody changed: their start, C3 0A 00 07 and the version's digits ("14"; 27 and 29 have 8KB).
    if (rom[0] == 0xC3 && rom[1] == 0x0A && rom[2] == 0x00 && rom[3] == 0x07 && (rom[4] == '1' || rom[4] == '2'))
        *size = rom[4] == '1' ? NABU_ROM_MIN_SIZE : NABU_ROM_MAX_SIZE;
    return NULL;
}

// name: which it is; "14 E72A": a changed one, with the sum of its first 4KB; else "?", the sum, and "/8" if it seems to
// have 8KB.
bool NabuPC_ReadRom(t_Z80CPU *cpu, char *name, size_t len)
{
    uint8_t *rom = &cpu->_z80PSRAM->RAM[NABU_ROM_BANK * MEMORY_PAGE_SIZE];
    uint32_t sum = 0, odd = 0, other = 0;
    bool     same = true;

    snprintf(name, len, "?");
    if (!NabuPC_OwnsRom() || !romEnabled || ramReal)
        return true;
    Z80CPU_writePhysicalIO(cpu, NABU_IO_CONTROL, controlReg & ~NABU_CTRL_ROMSEL);
    uint16_t probed = romProbe(cpu), size = probed;
    uint8_t  first = romByte(cpu, 0, &odd);
    for (int i = 1; i < 256; i++)                       // All the same: nothing there, or not decoded.
        same = same && romByte(cpu, (uint16_t)i, &odd) == first;
    if (!same)
    {
        for (int i = 0; i < NABU_ROM_MAX_SIZE; i++)     // All of it: the size is known after it.
        {
            uint8_t b = romByte(cpu, (uint16_t)i, &odd);
            other += rom[i] != b;
            rom[i] = b;
        }
        const char *known = romKnown(rom, &size, &sum);
        iplSize = size;
        if (known != NULL)
            snprintf(name, len, "%s", known);
        else if (rom[0] == 0xC3 && rom[3] == 0x07 && (rom[4] == '1' || rom[4] == '2') && rom[5] >= '0' && rom[5] <= '9')
            snprintf(name, len, "%c%c %04X", rom[4], rom[5], (unsigned)sum);
        else
            snprintf(name, len, "?%04X%s", (unsigned)sum, size == NABU_ROM_MAX_SIZE ? "/8" : "");
    }
    debugf("NabuPC: the NABU's ROM %s, %dKB (the RAM behind it says %d), starts %02X %02X %02X %02X, read twice %lu, not as before %lu\r\n",
           same ? "NOT READ" : name, size / 1024, probed / 1024, first, romByte(cpu, 1, &odd), romByte(cpu, 2, &odd), romByte(cpu, 3, &odd),
           (unsigned long)odd, (unsigned long)other);
    return !same;
}

static void nabuSetupRom(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, t_drvConfig *config)
{
    uint8_t *rom = &cpu->_z80PSRAM->RAM[NABU_ROM_BANK * MEMORY_PAGE_SIZE];
    uint32_t loaded = 0;

    memset(rom, 0xFF, NABU_ROM_MAX_SIZE);

    if (appConfig != NULL && config->romCount > 0 && config->romConfig != NULL &&
        config->romConfig[0].romFile != NULL && strlen(config->romConfig[0].romFile) > 0)
    {
        loaded = Z80CPU_ReadROM(appConfig, config->romConfig[0].romFile, NULL, NULL, NULL,
                                rom, NABU_ROM_MAX_SIZE, 0);
        if (loaded > 0)
        {
            romSize = (loaded <= NABU_ROM_MIN_SIZE) ? NABU_ROM_MIN_SIZE : NABU_ROM_MAX_SIZE;
            debugf("NabuPC: IPL from file '%s' (%lu bytes, overlay %04X)\r\n",
                   config->romConfig[0].romFile, (unsigned long)loaded, romSize);
        }
        else
        {
            debugf("NabuPC: IPL file '%s' not in FlashRAM, mirroring physical ROM\r\n",
                   config->romConfig[0].romFile);
        }
    }

    if (loaded == 0)
    {
        // Make sure the physical ROM is switched in (a soft restart of the picoZ80 can leave the
        // control register with the ROM out until the host reset that follows).
        Z80CPU_writePhysicalIO(cpu, NABU_IO_CONTROL, NABU_CTRL_VIDEO);     // As the IPL: the video relay stays.

        romSize = romProbe(cpu);

        Z80CPU_taskMirrorPhysicalToInternalRAM(cpu,
            ((uint32_t)NABU_ROM_BANK << 16) | 0x0000, 0x0000, romSize);
        uint32_t sum;
        (void)romKnown(rom, &romSize, &sum);
    }

    uint32_t cksum = 0;
    for (int i = 0; i < romSize; i++)
        cksum += rom[i];
    debugf("NabuPC: IPL %dKB in bank %d, cksum=%04X\r\n", romSize / 1024, NABU_ROM_BANK, cksum & 0xFFFF);
    debugf("  ROM[0000]: %02X %02X %02X %02X %02X %02X %02X %02X\r\n",
           rom[0x00], rom[0x01], rom[0x02], rom[0x03], rom[0x04], rom[0x05], rom[0x06], rom[0x07]);
}

// ---------------------------------------------------------------------------
// Reset callback
// ---------------------------------------------------------------------------
static uint8_t NabuPC_Reset(t_Z80CPU *cpu)
{
    // After a boot of a card's memory: ours again, RAM everywhere, the ROM over it below.
    if (physBoot)
    {
        physBoot     = false;
        overlayTaken = false;
        nabuPhysIO(cpu, false);
        for (int blk = 0; blk < MEMORY_PAGE_BLOCKS; blk++)
            cpu->_membankPtr[blk] = ((uint32_t)MEMBANK_TYPE_RAM << 24) | ((uint32_t)NABU_RAM_BANK << 16) |
                                    (uint16_t)(blk * MEMORY_BLOCK_SIZE);
        cpu->_Z80.write = (Z80Write)NabuPC_writeByte;
    }

    if (ramReal)
    {
        ramReal = ramKeep = false;
        if (cpu->_Z80.read == (Z80Read)NabuPC_readByte)
            cpu->_Z80.read = ramSavedRead;
        Z80CPU_refreshRead   = false;
#ifndef NABU_HOST
        Z80CPU_fetchTail     = 0;
        Z80CPU_writeTail     = 0;
#endif
        cpu->refreshEnable   = ramRefreshOn;
        cpu->refreshInterval = ramRefreshN;
        for (int blk = 0; blk < MEMORY_PAGE_BLOCKS; blk++)
            cpu->_membankPtr[blk] = ((uint32_t)MEMBANK_TYPE_RAM << 24) | ((uint32_t)NABU_RAM_BANK << 16) |
                                    (uint16_t)(blk * MEMORY_BLOCK_SIZE);
    }

    // Reset clears the control register: IPL ROM in, LEDs off.
    controlReg = 0x00;
    romEnabled = !overlayTaken;
    romToggleCount = 0;
    if (!nabuIsPhysical && !overlayTaken)
        nabuMapRom(cpu, true);

    // Reset all active interfaces.
    for (size_t i = 0; i < interfaceFuncMapSize; i++)
    {
        if (interfaceFuncMap[i].active && interfaceFuncMap[i].resetFuncPtr)
            interfaceFuncMap[i].resetFuncPtr(cpu);
    }

    return 0;
}

// ---------------------------------------------------------------------------
// Poll callback (runs between Z80 instruction slices on core 1, ~250ms)
// ---------------------------------------------------------------------------
static uint8_t __func_in_RAM(NabuPC_PollCB)(t_Z80CPU *cpu)
{
    for (size_t i = 0; i < interfaceFuncMapSize; i++)
    {
        if (interfaceFuncMap[i].active && interfaceFuncMap[i].pollFuncPtr)
            interfaceFuncMap[i].pollFuncPtr(cpu);
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Task processor (external events)
// ---------------------------------------------------------------------------
static uint8_t NabuPC_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
{
    for (size_t i = 0; i < interfaceFuncMapSize; i++)
    {
        if (interfaceFuncMap[i].active && interfaceFuncMap[i].taskFuncPtr)
            interfaceFuncMap[i].taskFuncPtr(cpu, task, param);
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Init — called from the config system.
//
// Two call modes:
//   ifName != NULL, config == NULL  → validate interface name
//   ifName == NULL, config != NULL  → configure driver
// ---------------------------------------------------------------------------
uint8_t NabuPC_Init(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig,
                    t_drvConfig *config, const char *ifName)
{
    uint8_t result = 0;

    // Mode 1: Validate interface name.
    if (ifName != NULL && config == NULL)
    {
        for (size_t i = 0; i < interfaceFuncMapSize; i++)
        {
            size_t nameLen = strlen(interfaceFuncMap[i].interfaceFuncName);
            if (strncasecmp(ifName, interfaceFuncMap[i].interfaceFuncName, nameLen) == 0 &&
                strlen(ifName) == nameLen)
            {
                result = 1;
                break;
            }
        }
        return result;
    }

    // Mode 2: Configure driver.
    if (ifName == NULL && config != NULL)
    {
        nabuIsPhysical = config->isPhysical;
        nabuCpu = cpu;
        cpu->appConfig = appConfig;

        debugf("NabuPC_Init: mode=%s ifCount=%d psram=%p\r\n",
               nabuIsPhysical ? "PHYSICAL" : "VIRTUAL", config->ifCount, cpu->_z80PSRAM);

        if (cpu->_z80PSRAM)
        {
            if (!nabuIsPhysical)
            {
                // --- ROM image first: it fixes the overlay size ---
                romBank = NABU_ROM_BANK;
                nabuSetupRom(cpu, appConfig, config);
                iplSize = romSize;

                // --- Memory map ---
                // IPL ROM bank over the bottom romSize bytes, RAM bank everywhere else. Reads are
                // synchronised to the host clock's next edge; the speed is NabuPace.h's.
                for (int blk = 0; blk < MEMORY_PAGE_BLOCKS; blk++)
                {
                    uint16_t addr = blk * MEMORY_BLOCK_SIZE;
                    uint8_t memType = (addr < romSize) ? MEMBANK_TYPE_ROM : MEMBANK_TYPE_RAM;
                    uint8_t bank    = (addr < romSize) ? NABU_ROM_BANK : NABU_RAM_BANK;
                    cpu->_membankPtr[blk] = ((uint32_t)memType << 24)
                                          | ((uint32_t)bank << 16)
                                          | addr;
                    cpu->_memAttr[NABU_RAM_BANK][blk].tCycSync = true;
                    cpu->_memAttr[NABU_ROM_BANK][blk].tCycSync = true;
                }
                romEnabled = true;
                overlayTaken = false;
                controlReg = 0x00;

                // Override Z80 write callback so writes under the ROM go to RAM.
                cpu->_Z80.write = (Z80Write)NabuPC_writeByte;

#ifndef NABU_HOST
                nabuPaceInstall(cpu);
#endif

                // Clear all I/O handlers — unhandled ports fall through to physical bus cycles
                // (PSG, keyboard, printer, option cards, and the HCCA unless virtualised).
                for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
                    cpu->_z80PSRAM->ioPtr[idx] = NULL;

                // Only the low 8 address bits are decoded on the NABU.
                for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
                {
                    uint8_t port = idx & 0xFF;
                    if (port == NABU_IO_CONTROL)
                        cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc)NabuPC_IO_Control;
                    if (port == NABU_IO_VDP_DATA || port == NABU_IO_VDP_CTRL)
                        cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc)NabuPC_IO_VDP;
                }
            }
            else
            {
                // Physical mode: all memory is physical, the motherboard decodes the overlay itself.
                for (int blk = 0; blk < MEMORY_PAGE_BLOCKS; blk++)
                {
                    uint16_t addr = blk * MEMORY_BLOCK_SIZE;
                    cpu->_membankPtr[blk] = ((uint32_t)MEMBANK_TYPE_PHYSICAL << 24) | (0 << 16) | addr;
                }
            }

            // --- Register callbacks ---
            config->resetPtr = NabuPC_Reset;
            config->pollPtr  = NabuPC_PollCB;
            config->taskPtr  = NabuPC_TaskProcessor;

#ifdef INCLUDE_DBGSH
            // --- Debug shell hooks ---
            cpu->dbgHooks.machineName     = "NABU PC";
#endif

            // --- Initialise interfaces ---
            for (int ifIdx = 0; ifIdx < config->ifCount && config->ifConfig != NULL; ifIdx++)
            {
                t_drvIFConfig *ifCfg = &config->ifConfig[ifIdx];
                if (ifCfg->name == NULL)
                    continue;

                for (size_t i = 0; i < interfaceFuncMapSize; i++)
                {
                    if (strncasecmp(ifCfg->name, interfaceFuncMap[i].interfaceFuncName,
                                    strlen(interfaceFuncMap[i].interfaceFuncName)) == 0)
                    {
                        if (interfaceFuncMap[i].initFuncPtr(cpu, ifCfg))
                        {
                            interfaceFuncMap[i].active = true;
                            debugf("NabuPC: Interface '%s' active (%s)\r\n",
                                   ifCfg->name, ifCfg->isPhysical ? "physical" : "virtual");
                        }
                        break;
                    }
                }
            }

            // Force the ioPtr writes from the XIP cache out to PSRAM (see EinsteinTC01.c: Z80 RAM
            // traffic can evict dirty lines before any later clean).
            __dsb();
            xip_cache_clean_all();

            result = 1;
            debugf("NabuPC: Initialised, mode=%s\r\n",
                   nabuIsPhysical ? "PHYSICAL" : "VIRTUAL");
        }
    }

    return result;
}
