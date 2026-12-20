/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            EinsteinTC01.c
// Created:         Jun 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Tatung Einstein TC-01 Persona
//
//                  The Tatung Einstein TC-01 is a Z80A-based home computer running at 4MHz.
//                  This driver virtualises the FDC (WD1770) and ROM/RAM toggle mechanism.
//                  All other I/O (VDP, PSG, CTC, PIO, keyboard) passes through to the
//                  physical hardware.
//
//                  Memory map:
//                    0x0000-0x1FFF: ROM (X-TAL MOS) or RAM (toggled via port 0x24)
//                    0x2000-0xFFFF: RAM (always)
//
//                  Supports physical driver, physical/virtual interface, and full virtual modes.
//
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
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
#include "drivers/Tatung/EinsteinTC01.h"
#include "drivers/Tatung/EinsteinFDC.h"

// ---------------------------------------------------------------------------
// Module state
// ---------------------------------------------------------------------------
static bool einsteinIsPhysical = false;     // Driver-level physical mode.
static t_Z80CPU *einsteinCpu = NULL;

// ---------------------------------------------------------------------------
// Interface function map (same pattern as Sharp MZ drivers)
// ---------------------------------------------------------------------------
static t_EinsteinInterfaceFuncMap interfaceFuncMap[] = {
    {"EinsteinFDC", false, EinsteinFDC_Init, EinsteinFDC_Reset, EinsteinFDC_PollCB, EinsteinFDC_TaskProcessor},
};
static const size_t interfaceFuncMapSize = sizeof(interfaceFuncMap) / sizeof(interfaceFuncMap[0]);

// ---------------------------------------------------------------------------
// ROM/RAM overlay for 0x0000-0x1FFF
//
// On the real Einstein, ROM and RAM share the same address space:
//   - Reads (including instruction fetch) come from ROM when enabled, RAM when disabled
//   - Writes ALWAYS go to RAM regardless of toggle state
//
// Implementation:
//   - membankPtr for blocks 0-15 switches between ROM bank (MEMBANK_TYPE_ROM)
//     and RAM bank (MEMBANK_TYPE_RAM) on toggle.  Both fetchOpcode and readByte
//     use membankPtr, so reads resolve correctly to ROM or RAM.
//   - A custom Z80 write callback intercepts writes to 0x0000-0x1FFF when ROM is
//     enabled and redirects them to RAM bank 0.  The standard Z80CPU_writeByte is
//     always called afterwards for SERVICE_REQUESTS/BUSRQ handling.
// ---------------------------------------------------------------------------
static bool romEnabled = true;
static int romToggleCount = 0;              // Count ROM toggles (for debug shell).

// Custom Z80 write callback: on real Einstein hardware, writes always go to RAM
// regardless of the ROM toggle state.  When ROM is enabled, membankPtr points to
// ROM bank 1 (MEMBANK_TYPE_ROM) which silently drops writes — so we pre-write to
// RAM bank 0 here, then let Z80CPU_writeByte handle the bus cycle servicing.
static void __func_in_RAM(EinsteinTC01_writeByte)(void *context, uint16_t address, uint8_t value)
{
    if (romEnabled && address < EINSTEIN_ROM_SIZE)
    {
        t_Z80CPU *cpu = (t_Z80CPU *)context;
        cpu->_z80PSRAM->RAM[EINSTEIN_RAM_BANK * MEMORY_PAGE_SIZE + address] = value;
    }
    Z80CPU_writeByte(context, address, value);
}

// ---------------------------------------------------------------------------
// Physical RETI bus sequence for CTC daisy chain.
//
// In virtual mode with refreshEnable, the Z80-CTC monitors the physical data
// bus during M1 cycles for the RETI opcode sequence (ED 4D) to clear its
// in_service flag and release the daisy chain.  But refreshEnable M1 cycles
// read from PHYSICAL memory, not PSRAM — so the CTC never sees the RETI that
// the emulated Z80 executed from PSRAM.  Without this, the in_service flag
// stays set after the first interrupt, blocking all subsequent interrupts.
//
// Fix: write ED 4D into physical RAM at SP-2 (safe — the stack just popped
// the return address from there), M1-fetch both bytes so the CTC sees them
// on the bus, then restore the original RAM content.
// ---------------------------------------------------------------------------
static void __func_in_RAM(einsteinPhysicalReti)(t_Z80CPU *cpu)
{
    uint16_t addr = cpu->_Z80.sp.uint16_value - 2;
    uint8_t save0 = Z80CPU_readPhysicalMem(cpu, addr);
    uint8_t save1 = Z80CPU_readPhysicalMem(cpu, addr + 1);
    Z80CPU_writePhysicalMem(cpu, addr, 0xED);
    Z80CPU_writePhysicalMem(cpu, addr + 1, 0x4D);
    Z80CPU_fetchPhysicalMem(cpu, addr);
    Z80CPU_fetchPhysicalMem(cpu, addr + 1);
    Z80CPU_writePhysicalMem(cpu, addr, save0);
    Z80CPU_writePhysicalMem(cpu, addr + 1, save1);
}

// RETI callback — called when the emulated Z80 executes RETI.
// Generates the physical RETI bus sequence so the CTC clears in_service,
// then samples /INT for the Z80 library (same as default handler).
static void __func_in_RAM(EinsteinTC01_reti)(void *context)
{
    t_Z80CPU *cpu = (t_Z80CPU *)context;

    if (cpu->refreshEnable)
        einsteinPhysicalReti(cpu);

    // Sample /INT — same as default Z80CPU_reti.
    Z80_INLINE_INT(&cpu->_Z80, (((sio_hw_t *) 0xd0000000)->gpio_hi_in & 2) == 0);
}

// ---------------------------------------------------------------------------
// VDP I/O pass-through with inter-access timing enforcement.
//
// In virtual mode, instruction fetches from PSRAM produce no physical bus
// activity, so consecutive VDP I/O accesses can be as close as ~20ns apart.
// The TMS9129 VDP needs ~2µs between accesses (the write buffer needs time
// to transfer data to VRAM).  On real hardware, the Z80's instruction fetch
// bus cycles provide this gap naturally (~2-5µs depending on instruction).
//
// This handler forwards I/O to the physical bus and then waits for 8 host
// clock cycles (~2µs at 4 MHz) to enforce the minimum inter-access gap.
// ---------------------------------------------------------------------------
static uint8_t __func_in_RAM(EinsteinTC01_IO_VDP)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t result;
    if (read)
    {
        result = Z80CPU_readPhysicalIO(cpu, addr);
    }
    else
    {
        Z80CPU_writePhysicalIO(cpu, addr, data);
        result = data;
    }

    // Wait 16 full host clock cycles (~4µs at 4 MHz) for TMS9129 inter-access timing.
    // CLK is on GPIO 35 → gpio_hi_in bit 3.
    volatile uint32_t *hi_in = &((sio_hw_t *)0xd0000000)->gpio_hi_in;
    for (int i = 0; i < 16; i++)
    {
        while (!(*hi_in & (1u << 3))) tight_loop_contents();
        while ( (*hi_in & (1u << 3))) tight_loop_contents();
    }

    return result;
}

static uint8_t __func_in_RAM(EinsteinTC01_IO_RomToggle)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void)addr;
    romEnabled = !romEnabled;
    romToggleCount++;

    // Switch membankPtr between ROM bank (MEMBANK_TYPE_ROM) and RAM bank (MEMBANK_TYPE_RAM).
    // Writes to ROM region are handled by the custom write callback (EinsteinTC01_writeByte).
    uint8_t memType = romEnabled ? MEMBANK_TYPE_ROM : MEMBANK_TYPE_RAM;
    uint8_t bank    = romEnabled ? EINSTEIN_ROM_BANK : EINSTEIN_RAM_BANK;
    for (int blk = 0; blk < (EINSTEIN_ROM_SIZE / MEMORY_BLOCK_SIZE); blk++)
    {
        cpu->_membankPtr[blk] = ((uint32_t)memType << 24)
                              | ((uint32_t)bank << 16)
                              | (uint16_t)(blk * MEMORY_BLOCK_SIZE);
    }

    return read ? 0xFF : data;
}

// ---------------------------------------------------------------------------
// Reset callback
// ---------------------------------------------------------------------------
static uint8_t EinsteinTC01_Reset(t_Z80CPU *cpu)
{
    // On reset, ROM is enabled at 0x0000-0x1FFF.
    romEnabled = true;
    romToggleCount = 0;
    if (!einsteinIsPhysical)
    {
        for (int blk = 0; blk < (EINSTEIN_ROM_SIZE / MEMORY_BLOCK_SIZE); blk++)
        {
            cpu->_membankPtr[blk] = ((uint32_t)MEMBANK_TYPE_ROM << 24)
                                  | ((uint32_t)EINSTEIN_ROM_BANK << 16)
                                  | (uint16_t)(blk * MEMORY_BLOCK_SIZE);
        }
    }

    // Reset all active interfaces.
    for (size_t i = 0; i < interfaceFuncMapSize; i++)
    {
        if (interfaceFuncMap[i].active && interfaceFuncMap[i].resetFuncPtr)
            interfaceFuncMap[i].resetFuncPtr(cpu);
    }

    return 0;
}

// ---------------------------------------------------------------------------
// Poll callback (runs between Z80 instructions on core 1)
// ---------------------------------------------------------------------------
//static int einsteinPollCount = 0;
static uint8_t __func_in_RAM(EinsteinTC01_PollCB)(t_Z80CPU *cpu)
{
    // One-shot diagnostic: verify virtual mode state after game has loaded.
    //if (!einsteinIsPhysical && ++einsteinPollCount == 20)
    //{
    //    uint8_t *ram = &cpu->_z80PSRAM->RAM[EINSTEIN_RAM_BANK * MEMORY_PAGE_SIZE];
    //    // Block 16 = addr 0x2000 = first RAM block (bank 0); block 0 is ROM (bank 1).
    //    debugf("Einstein DIAG: refreshEnable=%d tCycSync=%d waitStates=%d (blk16,bank0)\r\n",
    //           cpu->refreshEnable,
    //           cpu->_memAttr[EINSTEIN_RAM_BANK][16].tCycSync,
    //           cpu->_memAttr[EINSTEIN_RAM_BANK][16].waitStates);
    //    debugf("Einstein DIAG: PC=%04X SP=%04X\r\n", Z80_PC(cpu->_Z80), Z80_SP(cpu->_Z80));
    //    debugf("Einstein DIAG: RAM[FC10]=%02X %02X %02X %02X %02X %02X %02X %02X\r\n",
    //           ram[0xFC10], ram[0xFC11], ram[0xFC12], ram[0xFC13],
    //           ram[0xFC14], ram[0xFC15], ram[0xFC16], ram[0xFC17]);
    //    debugf("Einstein DIAG: RAM[FCBA]=%02X %02X %02X %02X %02X %02X %02X %02X\r\n",
    //           ram[0xFCBA], ram[0xFCBB], ram[0xFCBC], ram[0xFCBD],
    //           ram[0xFCBE], ram[0xFCBF], ram[0xFCC0], ram[0xFCC1]);
    //    debugf("Einstein DIAG: RAM[AD69]=%02X %02X %02X %02X %02X %02X %02X %02X\r\n",
    //           ram[0xAD69], ram[0xAD6A], ram[0xAD6B], ram[0xAD6C],
    //           ram[0xAD6D], ram[0xAD6E], ram[0xAD6F], ram[0xAD70]);
    //}

    for (size_t i = 0; i < interfaceFuncMapSize; i++)
    {
        if (interfaceFuncMap[i].active && interfaceFuncMap[i].pollFuncPtr)
            interfaceFuncMap[i].pollFuncPtr(cpu);
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Task processor (external events: disk change, etc.)
// ---------------------------------------------------------------------------
static uint8_t EinsteinTC01_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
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
uint8_t EinsteinTC01_Init(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig,
                          t_drvConfig *config, const char *ifName)
{
    (void)appConfig;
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
        einsteinIsPhysical = config->isPhysical;
        einsteinCpu = cpu;

        debugf("EinsteinTC01_Init: mode=%s ifCount=%d psram=%p\r\n",
               einsteinIsPhysical ? "PHYSICAL" : "VIRTUAL", config->ifCount, cpu->_z80PSRAM);

        if (cpu->_z80PSRAM)
        {
            // --- Memory map setup ---
            if (!einsteinIsPhysical)
            {
                // Virtual mode: ROM bank (MEMBANK_TYPE_ROM) for 0x0000-0x1FFF,
                // RAM bank (MEMBANK_TYPE_RAM) for everything else.
                // membankPtr handles instruction fetch (fetchOpcode) and data read.
                // Custom write callback (EinsteinTC01_writeByte) redirects writes
                // in the ROM region to RAM bank 0.
                for (int blk = 0; blk < MEMORY_PAGE_BLOCKS; blk++)
                {
                    uint16_t addr = blk * MEMORY_BLOCK_SIZE;
                    uint8_t memType = (addr < EINSTEIN_ROM_SIZE) ? MEMBANK_TYPE_ROM : MEMBANK_TYPE_RAM;
                    uint8_t bank    = (addr < EINSTEIN_ROM_SIZE) ? EINSTEIN_ROM_BANK : EINSTEIN_RAM_BANK;
                    cpu->_membankPtr[blk] = ((uint32_t)memType << 24)
                                          | ((uint32_t)bank << 16)
                                          | addr;
                    // Sync memory access to host clock — throttles Z80 emulation to
                    // real 4 MHz speed so hardware gets proper timing.
                    cpu->_memAttr[bank][blk].tCycSync = true;
                }
                romEnabled = true;

                // Enable physical refresh cycles — generates M1 bus cycles on every
                // opcode fetch so the CTC sees proper timing for interrupt daisy chain
                // and counter clocking.  Without this, games using CTC interrupts
                // (e.g. Elite) fail because the CTC never sees M1 cycles.
                cpu->refreshEnable = true;

                // Override Z80 write callback so writes to ROM region go to RAM bank.
                cpu->_Z80.write = (Z80Write)EinsteinTC01_writeByte;

                // Override RETI callback — generates physical RETI bus sequence
                // so the CTC sees ED 4D on the data bus and clears in_service.
                cpu->_Z80.reti = EinsteinTC01_reti;

                // Clear all I/O handlers — unhandled ports fall through to physical
                // bus cycles in Z80CPU.c (keyboard, CTC, PIO, PSG, etc.).
                for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
                    cpu->_z80PSRAM->ioPtr[idx] = NULL;

                // Install virtual handlers only for ports that need interception.
                // VDP needs timing enforcement; ROM toggle is fully virtual.
                for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
                {
                    uint8_t port = idx & 0xFF;
                    if (port == EINSTEIN_IO_ROMTOGGLE)
                        cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc)EinsteinTC01_IO_RomToggle;
                    if (port == EINSTEIN_IO_VDP_DATA || port == EINSTEIN_IO_VDP_CTRL)
                        cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc)EinsteinTC01_IO_VDP;
                }
            }
            else
            {
                // Physical mode: all memory is physical.
                for (int blk = 0; blk < MEMORY_PAGE_BLOCKS; blk++)
                {
                    uint16_t addr = blk * MEMORY_BLOCK_SIZE;
                    cpu->_membankPtr[blk] = ((uint32_t)MEMBANK_TYPE_PHYSICAL << 24) | (0 << 16) | addr;
                }
            }

            // --- ROM setup (virtual mode) ---
            // If a ROM file is specified in the driver config, load it from SD card.
            // Otherwise mirror the physical ROM from the hardware.
            if (!einsteinIsPhysical)
            {
                bool romFromFile = false;
                if (config->romCount > 0 && config->romConfig != NULL &&
                    config->romConfig[0].romFile != NULL && strlen(config->romConfig[0].romFile) > 0)
                {
                    // Load ROM from file into PSRAM bank 1 (ROM bank).
                    t_CoreMsg msg = {.type = MSG_LOAD_FILE, .context = cpu};
                    snprintf(msg.fileOp.filename, MAX_IC_FILENAME_LEN, "%s", config->romConfig[0].romFile);
                    msg.fileOp.buffer = &cpu->_z80PSRAM->RAM[EINSTEIN_ROM_BANK * MEMORY_PAGE_SIZE];
                    msg.fileOp.size = EINSTEIN_ROM_SIZE;
                    msg.fileOp.diskNo = 0;
                    if (queue_try_add(&cpu->requestQueue, &msg))
                    {
                        debugf("EinsteinTC01: ROM from file '%s'\r\n", config->romConfig[0].romFile);
                        romFromFile = true;
                    }
                }
                if (!romFromFile)
                {
                    // Mirror physical ROM into PSRAM bank 1 (ROM bank).
                    // intAddr format: (bank << 16) | address.
                    Z80CPU_taskMirrorPhysicalToInternalRAM(cpu,
                        ((uint32_t)EINSTEIN_ROM_BANK << 16) | 0x0000, 0x0000, EINSTEIN_ROM_SIZE);
                    uint8_t *rom = &cpu->_z80PSRAM->RAM[EINSTEIN_ROM_BANK * MEMORY_PAGE_SIZE];
                    uint32_t cksum = 0;
                    for (int i = 0; i < EINSTEIN_ROM_SIZE; i++)
                        cksum += rom[i];
                    debugf("EinsteinTC01: ROM mirror bank %d, cksum=%04X, size=%d\r\n",
                           EINSTEIN_ROM_BANK, cksum & 0xFFFF, EINSTEIN_ROM_SIZE);
                    debugf("  ROM[0000]: %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X\r\n",
                           rom[0x00], rom[0x01], rom[0x02], rom[0x03], rom[0x04], rom[0x05], rom[0x06], rom[0x07],
                           rom[0x08], rom[0x09], rom[0x0A], rom[0x0B], rom[0x0C], rom[0x0D], rom[0x0E], rom[0x0F]);
                    debugf("  ROM[0038]: %02X %02X %02X %02X %02X %02X %02X %02X\r\n",
                           rom[0x38], rom[0x39], rom[0x3A], rom[0x3B], rom[0x3C], rom[0x3D], rom[0x3E], rom[0x3F]);
                    debugf("  ROM[0040]: %02X %02X %02X %02X %02X %02X %02X %02X\r\n",
                           rom[0x40], rom[0x41], rom[0x42], rom[0x43], rom[0x44], rom[0x45], rom[0x46], rom[0x47]);
                }
            }

            // --- Register callbacks ---
            config->resetPtr = EinsteinTC01_Reset;
            config->pollPtr  = EinsteinTC01_PollCB;
            config->taskPtr  = EinsteinTC01_TaskProcessor;

#ifdef INCLUDE_DBGSH
            // --- Debug shell hooks ---
            cpu->dbgHooks.machineName     = "Einstein TC-01";
            cpu->dbgHooks.fdcName         = "WD1770";
            cpu->dbgHooks.fdcTraceDump    = WD1770_dumpLog;
            extern bool fdc1770DbgEnabled;
            cpu->dbgHooks.fdcTraceEnabled = &fdc1770DbgEnabled;
#endif

            // --- Initialise interfaces ---
            for (int ifIdx = 0; ifIdx < config->ifCount && config->ifConfig != NULL; ifIdx++)
            {
                t_drvIFConfig *ifCfg = &config->ifConfig[ifIdx];
                if (ifCfg->name == NULL)
                    continue;

                // Find and initialise matching interface.
                for (size_t i = 0; i < interfaceFuncMapSize; i++)
                {
                    if (strncasecmp(ifCfg->name, interfaceFuncMap[i].interfaceFuncName,
                                    strlen(interfaceFuncMap[i].interfaceFuncName)) == 0)
                    {
                        if (interfaceFuncMap[i].initFuncPtr(cpu, ifCfg))
                        {
                            interfaceFuncMap[i].active = true;
                            debugf("EinsteinTC01: Interface '%s' active (%s)\r\n",
                                   ifCfg->name, ifCfg->isPhysical ? "physical" : "virtual");
                        }
                        break;
                    }
                }
            }

            // Force ioPtr writes from XIP cache to physical PSRAM.
            // The WD1770 disk-load response handler calls xip_cache_clean_all() +
            // xip_cache_invalidate_all() which would flush these anyway, but if the
            // cache lines were evicted before that clean (due to Z80 RAM traffic
            // filling the 32KB XIP cache), dirty ioPtr entries could be lost.
            // Cleaning now guarantees PSRAM has the correct function pointers.
            if (!einsteinIsPhysical)
            {
                __dsb();
                xip_cache_clean_all();
            }

            result = 1;
            debugf("EinsteinTC01: Initialised, mode=%s\r\n",
                   einsteinIsPhysical ? "PHYSICAL" : "VIRTUAL");
        }
    }

    return result;
}
