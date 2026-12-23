/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuConsole.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - ColecoVision, Sega 8 bit and NES cartridges on the NABU's hardware
//
//                  Both have the NABU's Z80 and VDP. Memory is all PSRAM here. Ports:
//                    ColecoVision  80-9F C0-DF controllers' mode, A0-BF VDP, E0-FF sound, controllers,
//                                  50-53 7F Super Game Module (AY sound, RAM)
//                    SG-1000       40-7F sound, 80-BF VDP, C0-FF controllers
//                  All others are empty, so that nothing written to them reaches NABU hardware.
//
//                  A Master System and a Game Gear have the SG-1000's ports, with another VDP and counters
//                  to read at 40-7F, and 3F (nationality). Their VDP is emulated with an F18A (NabuSega.c).
//
//                  A NES, a PC Engine and a Game Boy have another CPU, which is emulated with all the rest
//                  (NabuNes.c, NabuPce.c, NabuGb.c, NabuSnes.c, NabuA26.c). The Z80 is halted.
//
//                  Sound: the SN76489's three tones and noise are played by the AY's three channels.
//                  The noise takes a silent channel, or else shares the quietest.
//
//                  Interrupts: the VDP's only. On an SG-1000 it is the INT, as on the NABU, but nobody
//                  supplies a vector; on a ColecoVision it is the NMI. The Z80 emulation is then made not
//                  to see the INT pin and every instruction looks at it here. On a Master System or Game
//                  Gear it does not see it either, the emulated VDP makes the interrupts.
//
//                  Controllers: the keyboard is polled. Its arrow and special keys and the joysticks tell
//                  when they are released; other keys are held down a moment.
//
//                  Cartridges: ColecoVision up to 32K, and MegaCarts up to 512K; SG-1000 up to 48K, and
//                  with the Sega mapper up to 512K. Master System and Game Gear up to 1M, with the mappers
//                  of Sega (and 32K of RAM), Codemasters and two Korean ones.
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
#include <pico/stdlib.h>
#include "hardware/xip_cache.h"
#include "drivers/NABU/NabuPC.h"
#include "drivers/NABU/NabuConsole.h"
#include "drivers/NABU/NabuSega.h"
#include "drivers/NABU/NabuNes.h"
#include "drivers/NABU/NabuPce.h"
#include "drivers/NABU/NabuVec.h"
#include "drivers/NABU/NabuGal.h"
#include "drivers/NABU/NabuGaunt.h"
#include "drivers/NABU/NabuC64.h"
#include "drivers/NABU/NabuAgi.h"
#include "drivers/NABU/NabuSci.h"
#include "drivers/NABU/NabuAwe.h"
#include "drivers/NABU/NabuDoom.h"
#include "drivers/NABU/NabuWeb.h"
#include "drivers/NABU/NabuNative.h"
#include "drivers/NABU/NabuVideo.h"
#include "drivers/NABU/NabuTi.h"
#include "drivers/NABU/NabuGb.h"
#include "drivers/NABU/NabuA26.h"
#include "drivers/NABU/NabuXt.h"
#include "drivers/NABU/NabuText.h"
#include "drivers/NABU/NabuMenu.h"
#ifndef NABU_HOST
#include "hardware/gpio.h"
#include "hardware/structs/io_bank0.h"
#include "z80.pio.h"
#endif

#define CON_POLL_US         500             // A keyboard byte takes 1.4 ms.
#define CON_POLL_FETCHES    64
#define CON_HOLD_US         167000          // A key that has no release: 10 frames.
#define CON_RAM             (NABU_RAM_BANK * MEMORY_PAGE_SIZE)
#define CON_BIOS            (NABU_MSX_BIOS_BANK * MEMORY_PAGE_SIZE)
#define CON_EMPTY           (CON_BIOS + 0xE000)     // FFs.
#define CON_HALT            (CON_RAM + 0xC000)      // HALTs, if the Z80 is not needed.
#define CON_CART            (NABU_MSX_CART_BANK * MEMORY_PAGE_SIZE)

static t_NabuConsole conOn = NCON_NONE;
static bool          conStarting;                   // The code at F000 has not jumped to 0000 yet.
static uint8_t       conBanks;                      // MegaCart or Sega mapper: 16K banks, 0 = none.
static bool          conSgmRam, conSgmLow;          // Super Game Module RAM at 2000-7FFF, 0000-1FFF.
static bool          conKeypad;                     // ColecoVision controllers' mode.
static bool          conIntLow;
static uint8_t       conMapper, conSlot[4];             // Master System, Game Gear. The slots' banks; 3: the RAM's register.
static uint32_t      conCart;                           // Where the cartridge starts.
static uint8_t       conIoCtl;                          // Port 3F.
static uint8_t       conDigit;
static uint64_t      conDigitUntil;
static uint64_t      conStartUntil;                     // The Game Gear's START. A NES's START and SELECT,
static uint64_t      conSelectUntil, conAUntil;         // and A on the keyboard.
static uint64_t      conSnesUntil[6];                   // A SNES's A B X Y L R: those letters.
static bool          conRamSync;
static uint8_t       conCount;
static uint8_t       conSwap;                       // The keyboard is the other player's.
static uint8_t       conStick[2];                   // Pressed: up, down, left, right, left and right button.
static uint8_t       conKeys;                       // As conStick, of the keyboard's keys that tell their release.
static uint8_t       conHeld[2];                    // The same and a keypad key (FF = none), of those that do not.
static uint64_t      conHeldUntil[2];
static uint8_t       conJoyNext;
static uint8_t       conKeyQ[32], conKeyIn, conKeyOut;      // For an AGI game, all it sends.
static uint64_t      conPolled;
static t_MemoryFunc  conSavedIo[256];
static Z80Read       conSavedFetch, conSavedRead, conSavedNop, conSavedInta;
static Z80Write      conSavedWrite;

// Sound.
static uint16_t      snTone[3];
static uint8_t       snVol[4], snNoise, snLatch;    // snVol: 0 = loudest, 15 = off.
static uint8_t       ayReg[16], ayLatch;            // What the Super Game Module's AY was told.
static uint8_t       psgNow[14];                    // What the NABU's was.

enum { MAP_SEGA, MAP_CODEMASTERS, MAP_KOREA, MAP_KOREA8, MAP_KOREA8L };      // L: the last 8K are at 0000 (Nemesis).

#define CON_UP      0x01
#define CON_DOWN    0x02
#define CON_LEFT    0x04
#define CON_RIGHT   0x08
#define CON_BTN_L   0x10
#define CON_BTN_R   0x20

// ---------------------------------------------------------------------------
// Sound
// ---------------------------------------------------------------------------
static const uint8_t snLevel[16] = { 15, 14, 14, 13, 12, 12, 11, 10, 10, 9, 8, 8, 7, 6, 6, 0 };     // 2 dB steps in 3 dB steps.

void __func_in_RAM(NabuConsole_Psg)(t_Z80CPU *cpu, uint8_t reg, uint8_t data)
{
    if (psgNow[reg] == data)
        return;
    psgNow[reg] = data;
#ifndef NABU_HOST
    uint32_t irqs = save_and_disable_interrupts();     // The register and its value together: an interrupt
#endif                                                  // may play a sample (NabuSci).
    Z80CPU_writePhysicalIO(cpu, NABU_IO_PSG_ADDR, reg);
    Z80CPU_writePhysicalIO(cpu, NABU_IO_PSG_DATA, data);
#ifndef NABU_HOST
    restore_interrupts(irqs);
#endif
}

void __func_in_RAM(NabuConsole_PsgForget)(uint8_t reg)
{
    psgNow[reg] = 0xFF;
}

#define conPsg NabuConsole_Psg

// The AY's registers from all that the program wants to hear. Both chips' clocks make the same tone of
// the same period.
static void __func_in_RAM(conSound)(t_Z80CPU *cpu)
{
    uint16_t period[3];
    uint8_t  level[3], loud[3], mixer = 0x3F, noise = ayReg[6] & 0x1F;
    bool     free[3];

    // The module's AY keeps its channels.
    for (int i = 0; i < 3; i++)
    {
        uint8_t amp = ayReg[8 + i] & 0x1F;
        level[i]  = amp;
        loud[i]   = (amp & 0x10) ? 12 : amp;
        free[i]   = amp == 0;
        period[i] = (uint16_t)(ayReg[i * 2] | ((ayReg[i * 2 + 1] & 0x0F) << 8));
        if (!free[i])
            mixer = (uint8_t)((mixer & ~(0x09 << i)) | (ayReg[7] & (0x09 << i)));
    }

    // Tones: their own channel, or another free one, or the quietest if it is quieter.
    for (int t = 0; t < 3; t++)
    {
        uint8_t vol = snLevel[snVol[t]];
        int     ch  = -1;
        if (vol == 0)
            continue;
        for (int i = 0; i < 3 && ch < 0; i++)
        {
            if (free[(t + i) % 3])
                ch = (t + i) % 3;
        }
        if (ch < 0)
        {
            ch = 0;
            for (int i = 1; i < 3; i++)
            {
                if (loud[i] < loud[ch])
                    ch = i;
            }
            if (loud[ch] >= vol)
                continue;
        }
        free[ch]   = false;
        level[ch]  = loud[ch] = vol;
        period[ch] = snTone[t] == 0 ? 0x400 : snTone[t];
        mixer      = (uint8_t)((mixer | (0x08 << ch)) & ~(0x01 << ch));
    }

    uint8_t vol = snLevel[snVol[3]];
    if (vol > 0)
    {
        int      ch   = -1;
        uint16_t rate = (snNoise & 3) == 3 ? (snTone[2] == 0 ? 0x400 : snTone[2]) : (uint16_t)(0x10 << (snNoise & 3));
        for (int i = 2; i >= 0 && ch < 0; i--)
        {
            if (free[i])
                ch = i;
        }
        if (ch >= 0)
        {
            level[ch] = vol;
            if (snNoise & 4)
            {
                mixer = (uint8_t)((mixer | (0x01 << ch)) & ~(0x08 << ch));
                noise = rate > 31 ? 31 : (uint8_t)rate;
            }
            else                                        // Not noise but a low tone.
            {
                period[ch] = rate > 255 ? 4095 : (uint16_t)(rate * 16);
                mixer      = (uint8_t)((mixer | (0x08 << ch)) & ~(0x01 << ch));
            }
        }
        else if (snNoise & 4)
        {
            ch = 0;
            for (int i = 1; i < 3; i++)
            {
                if (loud[i] < loud[ch])
                    ch = i;
            }
            if (vol > loud[ch])
                level[ch] = vol;
            mixer &= (uint8_t)~(0x08 << ch);
            noise  = rate > 31 ? 31 : (uint8_t)rate;
        }
    }

    for (int i = 0; i < 3; i++)
    {
        if (level[i] != 0)
        {
            conPsg(cpu, (uint8_t)(i * 2), (uint8_t)period[i]);
            conPsg(cpu, (uint8_t)(i * 2 + 1), (uint8_t)(period[i] >> 8));
        }
    }
    conPsg(cpu, 6, noise);
    conPsg(cpu, 7, (uint8_t)(0x40 | mixer));            // The NABU's directions: A out, B in.
    for (int i = 0; i < 3; i++)
        conPsg(cpu, (uint8_t)(8 + i), level[i]);
}

static void __func_in_RAM(conSnWrite)(t_Z80CPU *cpu, uint8_t data)
{
    if (data & 0x80)
        snLatch = (data >> 4) & 7;
    int ch = snLatch >> 1;

    if (snLatch & 1)
        snVol[ch] = data & 0x0F;
    else if (ch == 3)
        snNoise = data & 0x07;
    else if (data & 0x80)
        snTone[ch] = (uint16_t)((snTone[ch] & 0x3F0) | (data & 0x0F));
    else
        snTone[ch] = (uint16_t)((snTone[ch] & 0x00F) | ((data & 0x3F) << 4));
    conSound(cpu);
}

void __func_in_RAM(NabuConsole_Sn)(t_Z80CPU *cpu, uint8_t data)
{
    conSnWrite(cpu, data);
}

// As if the module's AY had channel C (conSound leaves it alone): its tone and noise off, its volume the sample's.
void __func_in_RAM(NabuConsole_Talk)(t_Z80CPU *cpu, int level)
{
    if (level < 0)
    {
        if (ayReg[10] != 0)
        {
            ayReg[10] = 0;
            conSound(cpu);
        }
        return;
    }
    level = level < 1 ? 1 : level > 15 ? 15 : level;
    if (ayReg[10] == 0)
    {
        ayReg[7] |= 0x24;
        ayReg[10] = (uint8_t)level;
        conSound(cpu);
        return;
    }
    ayReg[10] = (uint8_t)level;
    NabuConsole_Psg(cpu, 10, (uint8_t)level);
}

static void __func_in_RAM(conAyWrite)(t_Z80CPU *cpu, uint8_t data)
{
    if (ayLatch > 13)
        return;                                         // The NABU's interrupt mask and status.
    ayReg[ayLatch] = data;
    if (ayLatch >= 11)
    {
        if (ayLatch == 13)
            psgNow[13] = (uint8_t)~data;                // Starts the envelope anew even if it is the same.
        conPsg(cpu, ayLatch, data);
    }
    else
    {
        conSound(cpu);
    }
}

// ---------------------------------------------------------------------------
// Memory
// ---------------------------------------------------------------------------
static void __func_in_RAM(conMap)(t_Z80CPU *cpu, uint32_t from, uint32_t to, uint32_t type, uint32_t psram, uint32_t mirror)
{
    uint32_t off = 0;

    for (uint32_t a = from; a < to; a += MEMORY_BLOCK_SIZE)
    {
        cpu->_membankPtr[a / MEMORY_BLOCK_SIZE] = (type << 24) | (psram + off);
        off += MEMORY_BLOCK_SIZE;
        if (off == mirror)
            off = 0;
    }
}

static void __func_in_RAM(conMapCart)(t_Z80CPU *cpu, int slot, uint8_t bank)
{
    conMap(cpu, (uint32_t)slot * 0x4000, (uint32_t)(slot + 1) * 0x4000, MEMBANK_TYPE_ROM, CON_CART + (uint32_t)(bank % conBanks) * 0x4000, 0);
}

static void __func_in_RAM(conMapSgm)(t_Z80CPU *cpu)
{
    if (conSgmLow)
        conMap(cpu, 0x0000, 0x2000, MEMBANK_TYPE_RAM, CON_RAM, 0);
    else
        conMap(cpu, 0x0000, 0x2000, MEMBANK_TYPE_ROM, CON_BIOS, 0);
    if (conSgmRam)
    {
        conMap(cpu, 0x2000, 0x8000, MEMBANK_TYPE_RAM, CON_RAM + 0x2000, 0);
    }
    else
    {
        conMap(cpu, 0x2000, 0x6000, MEMBANK_TYPE_ROM, CON_EMPTY, 0x2000);
        conMap(cpu, 0x6000, 0x8000, MEMBANK_TYPE_RAM, CON_RAM + 0x8000, 0x400);     // 1K, not the module's.
    }
}

// Master System and Game Gear.
static void __func_in_RAM(conSegaMap)(t_Z80CPU *cpu)
{
    if (conMapper >= MAP_KOREA8)                        // 8K each, at 8000, A000, 4000 and 6000.
    {
        static const uint16_t at[4] = { 0x8000, 0xA000, 0x4000, 0x6000 };
        conMap(cpu, 0, 0x4000, MEMBANK_TYPE_ROM, conCart, 0);
        if (conMapper == MAP_KOREA8L)
            conMap(cpu, 0, 0x2000, MEMBANK_TYPE_ROM, conCart + conBanks * 0x4000u - 0x2000u, 0);
        for (int i = 0; i < 4; i++)
            conMap(cpu, at[i], at[i] + 0x2000u, MEMBANK_TYPE_ROM, conCart + (uint32_t)(conSlot[i] % (conBanks * 2)) * 0x2000, 0);
        return;
    }
    for (int slot = 0; slot < 3; slot++)
        conMap(cpu, (uint32_t)slot * 0x4000, (uint32_t)(slot + 1) * 0x4000, MEMBANK_TYPE_ROM, conCart + (uint32_t)(conSlot[slot] % conBanks) * 0x4000, 0);
    if (conMapper == MAP_CODEMASTERS)
        return;
    conMap(cpu, 0, 0x400, MEMBANK_TYPE_ROM, conCart, 0);
    if (conSlot[3] & 0x08)
        conMap(cpu, 0x8000, 0xC000, MEMBANK_TYPE_RAM, CON_RAM + ((conSlot[3] & 0x04) ? 0x4000 : 0), 0);
}

// By the addresses that it writes to.
static uint8_t conSegaMapper(const uint8_t *rom, uint32_t size)
{
    int  sega = 0, korea = 0, korea8 = 0, pages = 0;
    bool header = false;

    if (size >= 0x8000)
    {
        uint16_t sum = (uint16_t)(rom[0x7FE6] | (rom[0x7FE7] << 8)), not = (uint16_t)(rom[0x7FE8] | (rom[0x7FE9] << 8));
        if (sum != 0 && (uint16_t)(sum + not) == 0)
            return MAP_CODEMASTERS;
    }
    for (uint32_t at = 0x1FF0; at < 0x8000; at = at * 2 + 0x10)
        header |= at + 16 <= size && memcmp(&rom[at], "TMR SEGA", 8) == 0;
    for (uint32_t i = 0; i + 2 < size; i++)
    {
        if (rom[i] != 0x32)                             // LD (nn),A
            continue;
        uint16_t a = (uint16_t)(rom[i + 1] | (rom[i + 2] << 8));
        sega   += a >= 0xFFFD;
        korea  += a == 0xA000;
        if (a <= 3)
        {
            korea8++;
            pages |= 1 << a;
        }
    }
    if (!header && pages == 0x0F && korea8 > sega && size > 0x8000)
        return rom[0] == 0 && rom[size - 0x2000] == 0xF3 ? MAP_KOREA8L : MAP_KOREA8;
    return (korea > sega || (korea >= 8 && !header)) && size > 0xC000 ? MAP_KOREA : MAP_SEGA;
}

static void conSegaInit(t_Z80CPU *cpu, uint32_t size)
{
    uint8_t *ram = &cpu->_z80PSRAM->RAM[CON_RAM];

    conCart = CON_CART + ((size & 0x3FFF) == 0x200 ? 0x200 : 0);        // A copier's header.
    size   -= conCart - CON_CART;
    uint32_t rounded = (size + 0x3FFF) & ~(uint32_t)0x3FFF;
    memset(&cpu->_z80PSRAM->RAM[conCart + size], 0xFF, rounded - size);
    conBanks  = (uint8_t)(rounded / 0x4000);
    conMapper = conSegaMapper(&cpu->_z80PSRAM->RAM[conCart], size);
    for (int i = 0; i < 4; i++)
        conSlot[i] = i == 3 ? 0 : (uint8_t)i;
    if (conMapper == MAP_CODEMASTERS)
        conSlot[2] = 0;
    if (conMapper >= MAP_KOREA8)
        memset(conSlot, 0, sizeof(conSlot));
    conSegaMap(cpu);
    conMap(cpu, 0xC000, 0x10000, MEMBANK_TYPE_RAM, CON_RAM + 0xC000, 0x2000);
    ram[0xC000] = 0xAB;                                 // As the Sega's own ROM leaves it.
    ram[0xDFFD] = 0;
    ram[0xDFFE] = 1;
    ram[0xDFFF] = 2;
    conMap(cpu, 0xF000, 0xF200, MEMBANK_TYPE_RAM, CON_RAM + 0xF000, 0);                 // The code that starts it.
}

static void __func_in_RAM(conSegaBank)(t_Z80CPU *cpu, uint16_t address, uint8_t value)
{
    int slot = -1;

    switch (conMapper)
    {
        case MAP_CODEMASTERS:
            if (address == 0x0000 || address == 0x4000 || address == 0x8000)
                slot = address >> 14;
            break;
        case MAP_KOREA8:
        case MAP_KOREA8L:
            if (address <= 3)
                slot = address;
            break;
        case MAP_KOREA:
            if (address == 0xA000)
                slot = 2;
            break;
        default:
            break;
    }
    if (slot < 0 && address >= 0xFFFC && (conMapper == MAP_SEGA || conMapper == MAP_KOREA))
        slot = address == 0xFFFC ? 3 : address - 0xFFFD;
    if (slot < 0)
        return;
    conSlot[slot] = value;
    conSegaMap(cpu);
}

static void conMapAll(t_Z80CPU *cpu, uint32_t size)
{
    if (NCON_IS_SEGA(conOn))
    {
        conSegaInit(cpu, size);
        return;
    }
    if (NCON_IS_OWN(conOn))
    {
        memset(&cpu->_z80PSRAM->RAM[CON_HALT], 0x76, 0x2000);
        conMap(cpu, 0x0000, 0x10000, MEMBANK_TYPE_ROM, CON_HALT, 0x2000);
        conMap(cpu, 0xF000, 0xF200, MEMBANK_TYPE_RAM, CON_RAM + 0xF000, 0);     // The code that starts it.
        conBanks = 0;
        return;
    }
    uint32_t rounded = (size + 0x1FFF) & ~(uint32_t)0x1FFF;

    memset(&cpu->_z80PSRAM->RAM[CON_CART + size], 0xFF, rounded - size);
    if (conOn == NCON_COLECO)
    {
        conBanks = size > 0x8000 ? (uint8_t)(size / 0x4000) : 0;
        conMapSgm(cpu);
        if (conBanks > 0)
        {
            conMapCart(cpu, 2, (uint8_t)(conBanks - 1));
            conMapCart(cpu, 3, 0);
            return;
        }
        conMap(cpu, 0x8000, 0x8000 + rounded, MEMBANK_TYPE_ROM, CON_CART, 0);
        if (rounded < 0x8000)
            conMap(cpu, 0x8000 + rounded, 0x10000, MEMBANK_TYPE_ROM, CON_EMPTY, 0x2000);
        return;
    }

    conBanks = size > 0xC000 ? (uint8_t)(rounded / 0x4000) : 0;
    if (conBanks > 0)
    {
        for (int slot = 0; slot < 3; slot++)
            conMapCart(cpu, slot, (uint8_t)slot);
    }
    else
    {
        conMap(cpu, 0x0000, rounded, MEMBANK_TYPE_ROM, CON_CART, 0);
        if (rounded < 0x8000)
            conMap(cpu, rounded, 0x8000, MEMBANK_TYPE_ROM, CON_EMPTY, 0x2000);
        if (rounded <= 0x8000)                          // The Castle's RAM. The others do not write there.
            conMap(cpu, 0x8000, 0xC000, MEMBANK_TYPE_RAM, CON_RAM + 0x8000, 0x2000);
        else
            conMap(cpu, rounded, 0xC000, MEMBANK_TYPE_ROM, CON_EMPTY, 0x2000);
    }
    conMap(cpu, 0xC000, 0x10000, MEMBANK_TYPE_RAM, CON_RAM + 0xF000, 0x400);        // So that the code at F000 stays.
}

// The code at F000 is done once anything is read from below.
static void __func_in_RAM(conStarted)(t_Z80CPU *cpu)
{
    conStarting = false;
    if (NCON_IS_SEGA(conOn))
        conMap(cpu, 0xF000, 0xF200, MEMBANK_TYPE_RAM, CON_RAM + 0xD000, 0);
    if (NCON_IS_OWN(conOn))
        conMap(cpu, 0xF000, 0xF200, MEMBANK_TYPE_ROM, CON_HALT + 0x1000, 0);
    if (conOn == NCON_COLECO)
    {
        uint32_t last = cpu->_membankPtr[0xEE00 / MEMORY_BLOCK_SIZE];
        uint32_t type = last & 0xFF000000;
        uint32_t at   = (last & 0x00FFFFFF) - CON_EMPTY;
        if (at < 0x2000)                                // No ROM there.
            conMap(cpu, 0xF000, 0xF200, type >> 24, CON_EMPTY + 0x1000, 0);
        else
            conMap(cpu, 0xF000, 0xF200, type >> 24, (last & 0x00FFFFFF) + 0x200, 0);
    }
}

void __func_in_RAM(NabuConsole_Reading)(t_Z80CPU *cpu, uint16_t address)
{
    if (conStarting && address < 0xF000)
        conStarted(cpu);
    if (address >= 0xFFC0 && conBanks > 0 && conOn == NCON_COLECO && !conStarting)
        conMapCart(cpu, 3, address & (conBanks - 1));
}

static uint8_t __func_in_RAM(NabuConsole_readByte)(void *context, uint16_t address)
{
    NabuConsole_Reading((t_Z80CPU *)context, address);
    return conSavedRead(context, address);
}

static void __func_in_RAM(NabuConsole_writeByte)(void *context, uint16_t address, uint8_t value)
{
    t_Z80CPU *cpu = (t_Z80CPU *)context;

    if (NCON_IS_SEGA(conOn))
        conSegaBank(cpu, address, value);
    else if (conBanks > 0 && conOn == NCON_SG1000 && address >= 0xFFFD)
        conMapCart(cpu, address - 0xFFFD, value);
    conSavedWrite(context, address, value);
}

// ---------------------------------------------------------------------------
// Interrupts
// ---------------------------------------------------------------------------
static void __func_in_RAM(conLook)(t_Z80CPU *cpu)
{
#ifndef NABU_HOST
    if (conOn == NCON_COLECO)
    {
        // The pin itself, the rest of the firmware sees it high.
        bool low = (io_bank0_hw->io[Z80_PIN_INT].status & IO_BANK0_GPIO0_STATUS_INFROMPAD_BITS) == 0;
        if (low && !conIntLow)
            z80_nmi(&cpu->_Z80);
        conIntLow = low;
    }
    else if (NCON_IS_SEGA(conOn))
    {
        NabuSega_Run(cpu);
    }
    else if (NCON_IS_OWN(conOn) && !conStarting)
    {
        if (conOn == NCON_NATIVE)
            NabuNative_Run(cpu);
        else
            NabuText_Run(cpu);
        conCount = CON_POLL_FETCHES;
    }
#endif
    if (++conCount >= CON_POLL_FETCHES)
    {
        conCount = 0;
        NabuConsole_Idle(cpu);
    }
}

static uint8_t __func_in_RAM(NabuConsole_fetchOpcode)(void *context, uint16_t address)
{
    if (conStarting)
        NabuConsole_Reading((t_Z80CPU *)context, address);
    conLook((t_Z80CPU *)context);
    return conSavedFetch(context, address);
}

// While the Z80 is halted.
static uint8_t __func_in_RAM(NabuConsole_nop)(void *context, uint16_t address)
{
    conLook((t_Z80CPU *)context);
    return conSavedNop(context, address);
}

// The NABU's vector must not be seen.
static uint8_t __func_in_RAM(NabuConsole_inta)(void *context, uint16_t address)
{
    t_Z80CPU *cpu = (t_Z80CPU *)context;
    uint8_t   im  = cpu->_Z80.im;

    cpu->_Z80.im = 1;                                   // No vector is read in this mode.
    (void)conSavedInta(context, address);
    cpu->_Z80.im = im;
    return 0xFF;
}

void NabuConsole_HideInt(bool hide)
{
#ifndef NABU_HOST
    gpio_set_inover(Z80_PIN_INT, hide ? GPIO_OVERRIDE_HIGH : GPIO_OVERRIDE_NORMAL);
#else
    (void)hide;
#endif
}

t_NabuConsole NabuConsole_On(void)
{
    return conOn;
}

// ---------------------------------------------------------------------------
// Controllers
// ---------------------------------------------------------------------------
// Right left up down >>> <<< NO YES
static const uint8_t conSpecial[8] = { CON_RIGHT, CON_LEFT, CON_UP, CON_DOWN, CON_BTN_R, CON_BTN_L, CON_BTN_R, CON_BTN_L };
// NABU joystick bits 0-4: left, down, right, up, fire.
static const uint8_t conJoyBit[5]  = { CON_LEFT, CON_DOWN, CON_RIGHT, CON_UP, CON_BTN_L };
// Keypad 0-9 * # as the ColecoVision reads them.
static const uint8_t conPad[12]    = { 0x0A, 0x0D, 0x07, 0x0C, 0x02, 0x03, 0x0E, 0x05, 0x01, 0x0B, 0x09, 0x06 };

static volatile bool conExitAsk, conHelpAsk;
static bool          conHelpHas;                        // The native program asks for TV/NABU (helpAsked).

// Paddle 1 changed. A Sega Master System pad has button 2 on pin 9, a paddle input of the NABU's: it sends nothing
// when pressed and a burst of 84h and four status bytes (C0h-DFh) when let go. So it is a tap of the second button
// (the right one, B, II), on release; more of it while that is held is the same tap (as the MSX BIOS's SMSB2). It
// cannot be held down. In flash: SRAM is full, and it is only a key.
static void __attribute__((noinline)) conPaddle(uint64_t now)
{
    if (!(conHeld[0] & CON_BTN_R) || now >= conHeldUntil[0])
    {
        conHeld[0]      = CON_BTN_R;
        conHeldUntil[0] = now + CON_HOLD_US;
    }
}

// TV/NABU in a native program that asks (t_NappApi.helpAsked): its menu, help and settings, not the end of it.
bool NabuConsole_HelpAsked(void)
{
    conHelpHas = true;
    bool ask = conHelpAsk;
    conHelpAsk = false;
    return ask;
}

bool NabuConsole_ExitAsked(void)
{
    bool ask = conExitAsk;
    conExitAsk = false;
    return ask;
}

static void __func_in_RAM(conQueue)(uint8_t b)
{
    if ((uint8_t)(conKeyIn - conKeyOut) < sizeof(conKeyQ))
        conKeyQ[conKeyIn++ % sizeof(conKeyQ)] = b;
}

// The joysticks of a program that reads keys (NCON_WEB, NCON_VIDEO, NCON_TEXT): as the arrows, pressed (E0h-E3h)
// and let go (F0h-F3h), and the button as the key that does most there. In the text viewer an arrow held, of the
// keyboard or a joystick, comes again (CON_REP_US). A native program gets the joysticks' bytes as they are, and
// what they are at (NabuConsole_Joy).
static uint8_t  conJoySel, conJoyNow[2];
static uint8_t  conRepKey;                              // The arrow held, 0 if none.
static uint64_t conRepAt;
#define CON_REP_FIRST_US    400000
#define CON_REP_US          70000

static bool __attribute__((noinline)) conJoyByte(uint8_t b, uint64_t now)   // In flash: SRAM is full.
{
    if (b >= 0x80 && b < 0x84)
    {
        conJoySel = b & 3;
        return conOn != NCON_NATIVE;
    }
    if (b < 0xA0 || b >= 0xC0)
    {
        if (conOn == NCON_TEXT && b >= 0xE0 && b < 0xE4)
        {
            conRepKey = b;
            conRepAt  = now + CON_REP_FIRST_US;
        }
        else if (conOn == NCON_TEXT && b >= 0xF0 && b < 0xF4 && conRepKey == (uint8_t)(b - 0x10))
            conRepKey = 0;
        return false;
    }
    if (conJoySel > 1)
        return conOn != NCON_NATIVE;
    uint8_t s = b & 0x1F, was = conJoyNow[conJoySel];
    conJoyNow[conJoySel] = s;
    if (conOn == NCON_NATIVE)
        return false;
    static const uint8_t arrow[4] = { 0xE1, 0xE3, 0xE0, 0xE2 };    // The joystick's left, down, right, up.
    for (int i = 0; i < 4; i++)
    {
        if (!(((s ^ was) >> i) & 1))
            continue;
        bool on = (s >> i) & 1;
        conQueue(on ? arrow[i] : (uint8_t)(arrow[i] + 0x10));
        if (conOn == NCON_TEXT && on)
        {
            conRepKey = arrow[i];
            conRepAt  = now + CON_REP_FIRST_US;
        }
        else if (conOn == NCON_TEXT && conRepKey == arrow[i])
            conRepKey = 0;
    }
    if ((s & 0x10) && !(was & 0x10))                    // The button: a link followed, a pause, a screen on.
        conQueue(conOn == NCON_WEB ? '\r' : 0xE7);
    return true;
}

static void __attribute__((noinline)) conRepeat(uint64_t now)
{
    if (conOn != NCON_TEXT)
    {
        conRepKey = 0;
        return;
    }
    if (now < conRepAt)
        return;
    conQueue(conRepKey);
    conRepAt = now + CON_REP_US;
}

uint8_t NabuConsole_Joy(int n)
{
    return n == 0 || n == 1 ? conJoyNow[n] : 0;
}

static void __func_in_RAM(conKeyByte)(t_Z80CPU *cpu, uint8_t b, uint64_t now)
{
    if (conOn == NCON_NATIVE && b == 0xEA)              // TV/NABU: the program's menu if it has one (it asked),
    {                                                   // else the program ends.
        if (conHelpHas)
            conHelpAsk = true;
        else
            conExitAsk = true;
        return;
    }
    if (conOn == NCON_AGI || conOn == NCON_SCI || conOn == NCON_AWE || conOn == NCON_DOOM || conOn == NCON_WEB || conOn == NCON_VIDEO || conOn == NCON_NATIVE || conOn == NCON_TEXT || conOn == NCON_XT ||
        ((conOn == NCON_TI || conOn == NCON_C64) && (b < 0x80 || b >= 0xC0)))  // The TI, the C64: not the joysticks.
    {
        if ((conOn == NCON_WEB || conOn == NCON_VIDEO || conOn == NCON_TEXT || conOn == NCON_NATIVE) && conJoyByte(b, now))
            return;
        conQueue(b);
        return;
    }
    if (b < 0x80 && NCON_IS_OWN(conOn))
    {
        if (b >= '0' && b <= '9')
        {
            conDigit      = b - '0';
            conDigitUntil = now + CON_HOLD_US;
        }
        if (b == '\r')
            conStartUntil = now + CON_HOLD_US;
        else if (b == '\t' || b == 0x1B)
            conSelectUntil = now + CON_HOLD_US;
        else if (b == ' ')
            conAUntil = now + CON_HOLD_US;
        if (conOn == NCON_SNES)
        {
            static const char letter[6] = { 'a', 'b', 'x', 'y', 'l', 'r' };
            for (int i = 0; i < 6; i++)
            {
                if ((b | 0x20) == letter[i])
                    conSnesUntil[i] = now + CON_HOLD_US;
            }
        }
    }
    else if (b < 0x80)
    {
        if (b >= '0' && b <= '9')
            conHeld[1] = conPad[b - '0'];
        else if (b == '-' || b == '*')
            conHeld[1] = conPad[10];
        else if (b == '=' || b == '#')
            conHeld[1] = conPad[11];
        else if (b == ' ' || b == '\r')
            conHeld[0] = CON_BTN_L;
        else
            return;
        conHeldUntil[(b == ' ' || b == '\r') ? 0 : 1] = now + CON_HOLD_US;
    }
    else if (b < 0x84)
    {
        conJoyNext = b & 1;                             // Joysticks 1 and 2; 3 and 4 are not fitted.
    }
    else if (b == 0x84)
    {
        conPaddle(now);
    }
    else if (b >= 0xA0 && b < 0xC0)
    {
        uint8_t s = 0;
        for (int i = 0; i < 5; i++)
        {
            if ((b >> i) & 1)
                s |= conJoyBit[i];
        }
        conStick[conJoyNext] = s;
    }
    else if (b >= 0xE0 && b < 0xE8)
    {
        conKeys |= conSpecial[b - 0xE0];
    }
    else if (b >= 0xF0 && b < 0xF8)
    {
        conKeys &= (uint8_t)~conSpecial[b - 0xF0];
    }
    else if (b == 0xE8)                                 // SYM
    {
        conSwap ^= 1;
    }
    else if (b == 0xEA && NCON_IS_OWN(conOn))           // TV/NABU
    {
        conSelectUntil = now + CON_HOLD_US;
    }
    else if (b == 0xE9 && (conOn == NCON_GG || NCON_IS_OWN(conOn)))            // PAUSE
    {
        conStartUntil = now + CON_HOLD_US;
    }
    else if (b == 0xE9 && conOn != NCON_COLECO)
    {
        z80_nmi(&cpu->_Z80);
    }
}

void __func_in_RAM(NabuConsole_Idle)(t_Z80CPU *cpu)
{
    if (conOn == NCON_NONE)
        return;
    uint64_t now = time_us_64();
    if (now - conPolled < CON_POLL_US)
        return;
    conPolled = now;
    if (Z80CPU_readPhysicalIO(cpu, NABU_IO_KBD_CTRL) & 0x02)
    {
        uint8_t b = Z80CPU_readPhysicalIO(cpu, NABU_IO_KBD_DATA);
        if (NabuMenu_HoldLook && NabuMenu_Held(b))
            conExitAsk = conOn == NCON_NATIVE;
        else
            conKeyByte(cpu, b, now);
    }
    if (conRepKey != 0)
        conRepeat(now);
    if (now >= conHeldUntil[0])
        conHeld[0] = 0;
    if (now >= conHeldUntil[1])
        conHeld[1] = 0xFF;
}

// What a player presses. The first has the keyboard.
static uint8_t __func_in_RAM(conPlayer)(int player)
{
    player ^= conSwap;
    return (uint8_t)(conStick[player] | (player == 0 ? (conKeys | conHeld[0]) : 0));
}

int __func_in_RAM(NabuConsole_Key)(void)
{
    if (conKeyIn == conKeyOut)
        return -1;
    return conKeyQ[conKeyOut++ % sizeof(conKeyQ)];
}

bool __func_in_RAM(NabuConsole_Digit)(int digit)
{
    return conDigit == digit && time_us_64() < conDigitUntil;
}

// The joystick's button is A.
uint8_t __func_in_RAM(NabuConsole_NesPad)(int player)
{
    uint8_t s = conStick[player ^ conSwap], k = (player ^ conSwap) == 0 ? conKeys : 0, p = s | k, v = 0;
    uint64_t now = time_us_64();

    if ((s & CON_BTN_L) || (k & CON_BTN_R)) v |= 0x01;
    if (k & CON_BTN_L) v |= 0x02;
    if ((player ^ conSwap) == 0 && (conHeld[0] & CON_BTN_R)) v |= 0x02;    // A Master System pad's button 2: B.
    if (player == 0)
    {
        if (now < conAUntil)      v |= 0x01;
        if (now < conSelectUntil) v |= 0x04;
        if (now < conStartUntil)  v |= 0x08;
    }
    if (p & CON_UP)    v |= 0x10;
    if (p & CON_DOWN)  v |= 0x20;
    if (p & CON_LEFT)  v |= 0x40;
    if (p & CON_RIGHT) v |= 0x80;
    return v;
}

// The joystick's button is B (jump, the sword), and so is the space bar. >>> is A, <<< Y; the letters a b x y l r too.
uint16_t __func_in_RAM(NabuConsole_SnesPad)(int player)
{
    uint8_t  s = conStick[player ^ conSwap], k = (player ^ conSwap) == 0 ? conKeys : 0, p = s | k;
    uint16_t v = 0;
    uint64_t now = time_us_64();

    if (s & CON_BTN_L) v |= 0x8000;
    if (k & CON_BTN_L) v |= 0x4000;
    if (k & CON_BTN_R) v |= 0x0080;
    if ((player ^ conSwap) == 0 && (conHeld[0] & CON_BTN_R)) v |= 0x0080;  // A Master System pad's button 2: A.
    if (player == 0)
    {
        static const uint16_t bit[6] = { 0x0080, 0x8000, 0x0040, 0x4000, 0x0020, 0x0010 };
        for (int i = 0; i < 6; i++)
        {
            if (now < conSnesUntil[i])
                v |= bit[i];
        }
        if (now < conAUntil)      v |= 0x8000;
        if (now < conSelectUntil) v |= 0x2000;
        if (now < conStartUntil)  v |= 0x1000;
    }
    if (p & CON_UP)    v |= 0x0800;
    if (p & CON_DOWN)  v |= 0x0400;
    if (p & CON_LEFT)  v |= 0x0200;
    if (p & CON_RIGHT) v |= 0x0100;
    return v;
}

static uint8_t __func_in_RAM(conColecoRead)(int player)
{
    uint8_t p = conPlayer(player);
    uint8_t v = 0x7F;

    if (conKeypad)
    {
        if ((player ^ conSwap) == 0 && conHeld[1] != 0xFF)
            v = 0x70 | conHeld[1];
        return (p & CON_BTN_R) ? (v & 0xBF) : v;
    }
    if (p & CON_UP)    v &= (uint8_t)~0x01;
    if (p & CON_RIGHT) v &= (uint8_t)~0x02;
    if (p & CON_DOWN)  v &= (uint8_t)~0x04;
    if (p & CON_LEFT)  v &= (uint8_t)~0x08;
    if (p & CON_BTN_L) v &= (uint8_t)~0x40;
    return v;
}

static uint8_t __func_in_RAM(conSegaRead)(bool second)
{
    uint8_t a = (uint8_t)~conPlayer(0), b = (uint8_t)~conPlayer(1);     // Up down left right left right.

    if (!second)
        return (uint8_t)((a & 0x3F) | (b << 6));
    return (uint8_t)(((b >> 2) & 0x0F) | 0xF0);
}

// Master System, Game Gear. What port 3F puts out on the controllers' TH pins can be read on an export console.
static uint8_t __func_in_RAM(conSegaPad)(bool second)
{
    uint8_t v = conSegaRead(second);

    if (second)
    {
        if (!(conIoCtl & 0x02) && !(conIoCtl & 0x20))
            v &= 0xBF;
        if (!(conIoCtl & 0x08) && !(conIoCtl & 0x80))
            v &= 0x7F;
    }
    return v;
}

// ---------------------------------------------------------------------------
// Ports
// ---------------------------------------------------------------------------
static uint8_t __func_in_RAM(conSgmIo)(t_Z80CPU *cpu, bool read, uint8_t port, uint8_t data)
{
    switch (port)
    {
        case 0x50:
            if (!read)
                ayLatch = data & 0x0F;
            break;
        case 0x51:
            if (!read)
                conAyWrite(cpu, data);
            break;
        case 0x52:
            if (read)
                return ayReg[ayLatch];
            break;
        case 0x53:
            if (!read)
            {
                conSgmRam = data & 1;
                conMapSgm(cpu);
            }
            break;
        case 0x7F:
            if (!read)
            {
                conSgmLow = (data & 2) == 0;
                conMapSgm(cpu);
            }
            break;
    }
    return 0xFF;
}

static uint8_t __func_in_RAM(conSegaIo)(t_Z80CPU *cpu, bool read, uint8_t port, uint8_t data)
{
    static const uint8_t gear[7] = { 0xC0, 0x7F, 0xFF, 0x00, 0xFF, 0x00, 0xFF };

    switch (port >> 6)
    {
        case 0:
            if (conOn == NCON_GG && port < 7)
                return port == 0 && time_us_64() < conStartUntil ? 0x40 : gear[port];
            if (!read && (port & 1))
                conIoCtl = data;
            return 0xFF;
        case 1:
            if (read)
                return NabuSega_Counter(port & 1);
            conSnWrite(cpu, data);
            return 0xFF;
        case 2:
            return NabuSega_VDP(cpu, read, port & 1, data);
        default:
            return read ? conSegaPad(port & 1) : 0xFF;
    }
}

static uint8_t __func_in_RAM(NabuConsole_IO)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t port = (uint8_t)addr, result = 0xFF;

    NabuConsole_Idle(cpu);
    if (NCON_IS_OWN(conOn))
        return result;
    if (NCON_IS_SEGA(conOn))
        return conSegaIo(cpu, read, port, data);
    if (conOn == NCON_COLECO)
    {
        switch (port >> 5)
        {
            case 5:
                return NabuPC_VDP(cpu, read, (port & 1) ? NABU_IO_VDP_CTRL : NABU_IO_VDP_DATA, data);
            case 4:
                if (!read)
                    conKeypad = true;
                break;
            case 6:
                if (!read)
                    conKeypad = false;
                break;
            case 7:
                if (read)
                    result = conColecoRead((port >> 1) & 1);
                else
                    conSnWrite(cpu, data);
                break;
            default:
                result = conSgmIo(cpu, read, port, data);
                break;
        }
    }
    else
    {
        switch (port >> 6)
        {
            case 1:
                if (!read)
                    conSnWrite(cpu, data);
                break;
            case 2:
                return NabuPC_VDP(cpu, read, (port & 1) ? NABU_IO_VDP_CTRL : NABU_IO_VDP_DATA, data);
            case 3:
                if (read)
                    result = conSegaRead(port & 1);
                break;
        }
    }
    VIRTUAL_IO_WAIT(cpu);
    return result;
}

// ---------------------------------------------------------------------------
// Cartridges
// ---------------------------------------------------------------------------
static bool conColecoHeader(const uint8_t *rom)
{
    return (rom[0] == 0xAA && rom[1] == 0x55) || (rom[0] == 0x55 && rom[1] == 0xAA);
}

bool NabuConsole_IsCart(t_NabuConsole type, const uint8_t *rom, uint32_t size)
{
    if (type == NCON_MSX2)
        return NabuMSX_IsCart(rom, size, true);
    if (type == NCON_NES)
        return NabuNes_Supported(rom, size);
    if (type == NCON_PCE)
        return NabuPce_Supported(rom, size);
    if (type == NCON_GB)
        return NabuGb_Supported(rom, size);
    if (type == NCON_SNES)
        return NabuSnes_Supported(rom, size);
    if (type == NCON_VEC)
        return NabuVec_Supported(rom, size);
    if (type == NCON_GAL)
        return NabuGal_Supported(rom, size);
    if (type == NCON_AGI || type == NCON_SCI || type == NCON_AWE || type == NCON_DOOM || type == NCON_WEB || type == NCON_VIDEO || type == NCON_TI || type == NCON_GAUNT || type == NCON_NATIVE)
        return true;                                    // The menu has looked.
    if (type == NCON_C64)
        return NabuC64_IsFile(rom, size);
    if (type == NCON_A26)
        return NabuA26_Supported(rom, size);
    if (type == NCON_TEXT || type == NCON_XT)
        return true;
    if (size < 0x400 || size > (NCON_IS_SEGA(type) ? NCON_CART_MAX + 0x200 : NMSX_CART_MAX))
        return false;
    if (type != NCON_COLECO)
        return true;                                    // Nothing tells.
    if (size <= 0x8000)
        return conColecoHeader(rom);
    return (size & (size - 1)) == 0 && conColecoHeader(rom + size - 0x4000);
}

// ---------------------------------------------------------------------------
// Start and stop
// ---------------------------------------------------------------------------
static void conFlush(void)
{
    __dsb();
    xip_cache_clean_all();                              // As in NabuPC_Init.
}

// The big ones share their RAM (OVERLAY in main_memmap_partition_*.ld). Until one is loaded, only its functions and
// constants that are in flash can be used: NabuXxx_Supported and the like.
#ifndef NABU_HOST
#define CON_PLUGIN(name)                                                                                              \
    do                                                                                                                \
    {                                                                                                                 \
        extern uint8_t __load_start_plugin_##name[], __load_stop_plugin_##name[], __plugin_##name[];                  \
        extern uint8_t __pluginbss_##name[], __pluginbss_##name##_end[];                                              \
        memcpy(__plugin_##name, __load_start_plugin_##name, __load_stop_plugin_##name - __load_start_plugin_##name);  \
        memset(__pluginbss_##name, 0, __pluginbss_##name##_end - __pluginbss_##name);                                 \
    } while (0)
#else
#define CON_PLUGIN(name) (void)0
#endif

void NabuConsole_Load(t_NabuConsole type)
{
    if (NCON_IS_SEGA(type))
        CON_PLUGIN(sega);
    if (type == NCON_MSX2)
        CON_PLUGIN(msx2);
#ifndef NABU_HOST
    __dsb();
    __isb();
#endif
}

void NabuConsole_Start(t_Z80CPU *cpu, t_NabuConsole type, uint32_t size)
{
    uint8_t *bios = &cpu->_z80PSRAM->RAM[CON_BIOS];

    if (conOn != NCON_NONE || type == NCON_NONE)
        return;
    NabuConsole_Load(type);
    conOn = type;
    if (!NCON_IS_OWN(type))
        memset(bios + NCON_COLECO_BIOS_SIZE, 0xFF, MEMORY_PAGE_SIZE - NCON_COLECO_BIOS_SIZE);
    memset(&cpu->_z80PSRAM->RAM[CON_RAM], 0, 0xF000);
    for (int bank = NABU_MSX_BIOS_BANK; bank < NABU_MSX_CART_BANK + NABU_CON_CART_BANKS; bank++)
    {
        for (int blk = 0; blk < MEMORY_PAGE_BLOCKS; blk++)
            cpu->_memAttr[bank][blk].tCycSync = !NCON_IS_FREE(type);    // Those have a clock of their own.
    }
    conRamSync = cpu->_memAttr[NABU_RAM_BANK][0].tCycSync;
    if (NCON_IS_FREE(type))
    {
        for (int blk = 0; blk < MEMORY_PAGE_BLOCKS; blk++)
            cpu->_memAttr[NABU_RAM_BANK][blk].tCycSync = false;
    }

    conStarting = true;
    conSgmRam   = conSgmLow = false;
    conKeypad   = false;
    conIntLow   = false;
    conCount    = 0;
    conSwap     = 0;
    conKeys     = 0;
    conJoyNext  = 0;
    conPolled   = 0;
    conIoCtl    = 0xFF;
    conStartUntil = conSelectUntil = conAUntil = conDigitUntil = 0;
    memset(conSnesUntil, 0, sizeof(conSnesUntil));
    memset(conStick, 0, sizeof(conStick));
    conHeld[0] = 0;
    conHeld[1] = 0xFF;
    conHeldUntil[0] = conHeldUntil[1] = 0;
    conMapAll(cpu, size);
    if (type == NCON_COLECO)                            // The code that starts it.
        conMap(cpu, 0xF000, 0xF200, MEMBANK_TYPE_RAM, CON_RAM + 0xF000, 0);

    // ROM out and the LEDs off; only the VDP interrupts.
    Z80CPU_writePhysicalIO(cpu, NABU_IO_CONTROL, NABU_CTRL_ROMSEL | NABU_CTRL_VIDEO);
    Z80CPU_writePhysicalIO(cpu, NABU_IO_PSG_ADDR, 7);
    Z80CPU_writePhysicalIO(cpu, NABU_IO_PSG_DATA, 0x7F);
    Z80CPU_writePhysicalIO(cpu, NABU_IO_PSG_ADDR, NABU_PSG_REG_PORTA);
    Z80CPU_writePhysicalIO(cpu, NABU_IO_PSG_DATA, NABU_INT_VDP);

    // Silence.
    memset(snTone, 0, sizeof(snTone));
    memset(snVol, 15, sizeof(snVol));
    memset(ayReg, 0, sizeof(ayReg));
    snNoise = snLatch = ayLatch = 0;
    ayReg[7] = 0x3F;
    for (uint8_t reg = 0; reg < 14; reg++)
        psgNow[reg] = 0xFF;
    conSound(cpu);

    // The display off, no interrupts, VRAM empty as after power on: not everybody clears it.
    static const uint8_t vdp[4] = { 0x80, 0x81, 0x00, 0x40 };
    (void)NabuPC_VDP(cpu, true, NABU_IO_VDP_CTRL, 0);
    for (int i = 0; i < 4; i++)
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, vdp[i]);
    for (int i = 0; i < 0x4000; i++)
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, 0);
    (void)NabuPC_VDP(cpu, true, NABU_IO_VDP_CTRL, 0);

    for (int port = 0; port < 256; port++)
        conSavedIo[port] = cpu->_z80PSRAM->ioPtr[port];
    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
        cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc)NabuConsole_IO;
    conSavedFetch   = cpu->_Z80.fetch_opcode;
    conSavedRead    = cpu->_Z80.read;
    conSavedWrite   = cpu->_Z80.write;
    conSavedNop     = cpu->_Z80.nop;
    conSavedInta    = cpu->_Z80.inta;
    cpu->_Z80.fetch_opcode = (Z80Read)NabuConsole_fetchOpcode;
    if (type == NCON_COLECO && conBanks > 0)
        cpu->_Z80.read = (Z80Read)NabuConsole_readByte;
    if (type != NCON_COLECO && !NCON_IS_OWN(type) && conBanks > 0)
        cpu->_Z80.write = (Z80Write)NabuConsole_writeByte;
    cpu->_Z80.nop   = (Z80Read)NabuConsole_nop;
    cpu->_Z80.inta  = (Z80Read)NabuConsole_inta;
    NabuConsole_HideInt(type != NCON_SG1000);
    if (NCON_IS_SEGA(type))
        NabuSega_Start(cpu, type == NCON_GG);
    conJoySel = conRepKey = 0;
    conJoyNow[0] = conJoyNow[1] = 0;
    if (type == NCON_TEXT)
    {
        conKeyIn = conKeyOut = 0;
        NabuText_Start(cpu, NCON_FILE(cpu, type), size, NabuMenu_Booted());
    }
    if (type == NCON_NATIVE)
    {
        conKeyIn = conKeyOut = 0;
        conExitAsk = conHelpAsk = conHelpHas = false;
        NabuNative_Start(cpu, (const char *)&cpu->_z80PSRAM->RAM[CON_CART]);
    }
    conFlush();
    debugf("NabuConsole: %s, cartridge %luK\r\n", type == NCON_COLECO ? "ColecoVision" : type == NCON_SMS ? "Master System" : type == NCON_GG ? "Game Gear" : type == NCON_NES ? "NES" : type == NCON_PCE ? "PC Engine" : type == NCON_VEC ? "Vectrex" : type == NCON_GAL ? "Galaga" : type == NCON_AGI ? "AGI" : type == NCON_SCI ? "SCI" : type == NCON_GB ? "Game Boy" : type == NCON_SNES ? "SNES" : type == NCON_AWE ? "Another World" : type == NCON_DOOM ? "Doom" : type == NCON_WEB ? "Web" : type == NCON_VIDEO ? "Video" : type == NCON_TI ? "TI-99/4A" : type == NCON_GAUNT ? "Gauntlet" : type == NCON_C64 ? "C64" : type == NCON_NATIVE ? "Native" : type == NCON_A26 ? "Atari 2600" : type == NCON_TEXT ? "Text" : type == NCON_XT ? "PC" : "SG-1000", (unsigned long)(size / 1024));
    if (NCON_IS_SEGA(type))
        debugf("NabuConsole: mapper %d\r\n", conMapper);
}

void NabuConsole_Stop(t_Z80CPU *cpu)
{
    if (conOn == NCON_NONE)
        return;
    if (NCON_IS_FREE(conOn))
    {
        // Only what is loaded.
        if (NCON_IS_SEGA(conOn))
            NabuSega_Stop(cpu);
        if (conOn == NCON_TEXT)
            NabuText_Stop(cpu);
        if (conOn == NCON_NATIVE)
            NabuNative_Stop(cpu);
        for (int blk = 0; blk < MEMORY_PAGE_BLOCKS; blk++)
            cpu->_memAttr[NABU_RAM_BANK][blk].tCycSync = conRamSync;
    }
    conOn = NCON_NONE;
    NabuConsole_HideInt(false);
    cpu->_Z80.fetch_opcode = conSavedFetch;
    cpu->_Z80.read  = conSavedRead;
    cpu->_Z80.write = conSavedWrite;
    cpu->_Z80.nop   = conSavedNop;
    cpu->_Z80.inta  = conSavedInta;
    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
        cpu->_z80PSRAM->ioPtr[idx] = conSavedIo[idx & 0xFF];
    for (int blk = 0; blk < MEMORY_PAGE_BLOCKS; blk++)
        cpu->_membankPtr[blk] = ((uint32_t)MEMBANK_TYPE_RAM << 24) | ((uint32_t)NABU_RAM_BANK << 16) |
                                ((uint32_t)blk * MEMORY_BLOCK_SIZE);
    conFlush();
}
