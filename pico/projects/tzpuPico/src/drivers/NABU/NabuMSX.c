/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuMSX.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - MSX cartridges on the NABU's hardware
//
//                  The NABU has the MSX1's Z80, VDP and PSG. Memory is all PSRAM here:
//                    slot 0  BIOS (C-BIOS, or a file), slot 1 cartridge, slot 3 64K RAM
//                  and the ports are translated:
//                    98-99   VDP                 NABU A0-A1
//                    A0-A2   PSG                 NABU 41/40, but for the I/O ports: on the NABU they are
//                                                the interrupt mask, on an MSX the joysticks
//                    A8-AB   PPI: slots, keyboard matrix. No cassette and no key click.
//                  All others are empty, so that nothing written to them reaches NABU hardware.
//
//                  Only the VDP interrupts, as on an MSX. The keyboard is polled: the NABU's sends
//                  characters when pressed, so a key is held down a moment, and presses and releases of
//                  the arrow and special keys and the joysticks.
//
//                  An MSX2 has the V9938 of NabuMsx2.c at 98-9B, the sub ROM in slot 2, 256K RAM with a mapper
//                  at FC-FF, and at B4-B5 a clock that does not run. Its Z80 runs on that VDP's time.
//
//                  With a disk (NabuMsx2Disk.c) it has 1M of RAM, the disk's registers in slot 1, and the
//                  clock runs.
//
//                  A BASIC program (NabuMSX_SetBasic) is typed in, as it were, by the cartridge of menu/msxbas.asm:
//                  BASIC's line input asks at port 2E for its lines, then RUN.
//
//                  Cartridges: up to 64K without mapper, ASCII8, ASCII16, Konami and Konami SCC up to 512K (an MSX2's: 2M, ASCII16 4M,
//                  ASCII16-X with its flash 8M, over 4M packed),
//                  or 2M on an MSX2. RAM in cartridges is not there. Of the SCC's sound, on an MSX2, only a
//                  channel that samples are streamed through (speech) is heard: on the AY's channel C.
//                  With the FM sound setting a MoonSound's FM and MSX-MUSIC are played on the AY's free channels.
//
// Copyright:       (c) 2026 NABU persona contributors
//                  C-BIOS: see NabuMsxBios.h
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
#ifndef NABU_HOST
#include "hardware/irq.h"
#include "hardware/sync.h"
#include "hardware/timer.h"
#else
#include <stdio.h>
#include <stdlib.h>
#endif
#include "drivers/NABU/NabuPC.h"
#include "drivers/NABU/NabuMSX.h"
#include "drivers/NABU/NabuMenu.h"
#include "drivers/NABU/NabuMsxBios.h"
#include "drivers/NABU/NabuMsx2Bios.h"
#include "drivers/NABU/NabuConsole.h"
#include "drivers/NABU/NabuMsx2.h"
#include "drivers/NABU/NabuMsx2Disk.h"
#include "ESP.h"

#define MSX_PAGE            0x4000
#define MSX_WIN             0x2000
#define MSX_WIN_BLOCKS      (MSX_WIN / MEMORY_BLOCK_SIZE)
#define MSX_NOWIN           0xFFFF
#define MSX_POLL_US         500             // A keyboard byte takes 1.4 ms.
#define MSX_HOLD_US         133000          // A key that has no release: 8 frames.
#define MSX_HELD            4

typedef enum { MAP_NONE = 0, MAP_SCC, MAP_KONAMI, MAP_ASCII8, MAP_ASCII16, MAP_ASCII16X } t_MsxMapper;

static bool        msxOn = false;
static bool        msxTwo;                          // An MSX2.
static uint8_t     msxSeg[4];                       // The RAM mapper's 16K pages.
static uint8_t     msxRtcReg, msxRtc[4][16], msxRtcMode;
static bool        msxRamSync;
static bool        msxDisk, msxDiskNext;            // There is one.
static bool        msxNextor, msxNextorNext;        // Its ROM is Nextor's, in 16K pages chosen at 4104.
static uint32_t     msxBas, msxBasNext;              // The BASIC program's bytes, msxBasAt of them given.
static uint32_t     msxBasAt;
bool               msxDiskIn;                       // Its registers are in page 1.
static bool        msxDiskReg;                      // They are if slot 1 is.
static uint8_t     msxSlots;                        // PPI port A.
static uint8_t     msxPortC;
static t_MsxMapper msxMapper;
static uint16_t    msxWin[8];                       // 8K page of the cartridge in each 8K of the Z80's.
static uint16_t    msxPages;
static uint8_t     msxPsgReg, msxPsgMix, msxPsg15, msxPsg10;
static bool        sccOn;                           // The SCC's, below.
static bool        msxFmBios;                       // MSX-MUSIC's ROM in slot 2, page 1 (msxMoonStart).
static void        sccWrite(uint16_t addr, uint8_t data);
static void __attribute__((noinline)) msxXWrite(t_Z80CPU *cpu, uint16_t addr, uint8_t data);
static void __attribute__((noinline)) msxMoonTick(t_Z80CPU *cpu, uint64_t now);
static bool __attribute__((noinline)) msxMoonPsg(t_Z80CPU *cpu, uint8_t data);
static uint8_t __attribute__((noinline)) msxMoonIO(bool read, uint8_t port, uint8_t data);
static uint8_t     msxRow[11];                      // Held keys: 0 = down.
static uint8_t     msxJoy[2];                       // 0 = pressed: up, down, left, right, A, B.
static uint8_t     msxJoyNext;                      // The joystick whose state comes next.
static uint8_t     msxHeldKey[MSX_HELD];
static uint64_t    msxHeldUntil[MSX_HELD];
static uint64_t    msxPolled;
static t_MemoryFunc msxSavedIo[256];
static Z80Write    msxSavedWrite;
static Z80Read     msxSavedNop, msxSavedInta, msxSavedFetch, msxSavedRead;

// ---------------------------------------------------------------------------
// Keyboard: row * 16 + bit of the MSX matrix; B0 and C0 + bit of the joysticks; FF = none
// ---------------------------------------------------------------------------
static const uint8_t msxAscii[128] =
{
    0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF, 0x75,0x73,0xFF,0xFF,0xFF,0x77,0xFF,0xFF,   // BS TAB GO
    0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF, 0xFF,0xFF,0xFF,0x72,0xFF,0xFF,0xFF,0xFF,   // ESC
    0x80,0x01,0x20,0x03,0x04,0x05,0x07,0x20, 0x11,0x00,0x10,0x13,0x22,0x12,0x23,0x24,
    0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07, 0x10,0x11,0x17,0x17,0x22,0x13,0x23,0x24,
    0x02,0x26,0x27,0x30,0x31,0x32,0x33,0x34, 0x35,0x36,0x37,0x40,0x41,0x42,0x43,0x44,
    0x45,0x46,0x47,0x50,0x51,0x52,0x53,0x54, 0x55,0x56,0x57,0x15,0x14,0x16,0x06,0x12,
    0x21,0x26,0x27,0x30,0x31,0x32,0x33,0x34, 0x35,0x36,0x37,0x40,0x41,0x42,0x43,0x44,
    0x45,0x46,0x47,0x50,0x51,0x52,0x53,0x54, 0x55,0x56,0x57,0x15,0x14,0x16,0x21,0x83,   // DEL
};

// E0-EF: right left up down >>> <<< NO YES SYM PAUSE TV
static const uint8_t msxSpecial[16] =
{
    0x87,0x84,0x85,0x86, 0x66,0x74,0xB5,0xB4, 0x67,0x65,0x76,0xFF, 0xFF,0xFF,0xFF,0xFF, // cursor, F2 STOP B A F3 F1 SELECT
};

// NABU joystick bits 0-4: left, down, right, up, fire.
static const uint8_t msxStick[5] = { 2, 1, 3, 0, 4 };

static void __func_in_RAM(msxKey)(uint8_t key, bool down)
{
    uint8_t *p, bit = (uint8_t)(1u << (key & 7));

    if (key < 0xB0)
        p = &msxRow[key >> 4];
    else if (key < 0xD0)
        p = &msxJoy[(key >> 4) - 0x0B];
    else
        return;
    *p = down ? (*p & (uint8_t)~bit) : (*p | bit);
}

static void __func_in_RAM(msxRelease)(uint64_t now)
{
    for (int i = 0; i < MSX_HELD; i++)
    {
        if (msxHeldKey[i] != 0xFF && now >= msxHeldUntil[i])
        {
            msxKey(msxHeldKey[i], false);
            msxHeldKey[i] = 0xFF;
        }
    }
}

// Paddle 1: a Sega Master System pad's button 2 being let go (NabuConsole.c conPaddle). A tap of joystick 1's
// trigger B, held as a key is; more of it meanwhile is the same tap. In flash: SRAM is full, and it is only a key.
static void __attribute__((noinline)) msxPaddle(uint64_t now)
{
    for (int i = 0; i < MSX_HELD; i++)
    {
        if (msxHeldKey[i] == 0xB5)
            return;
    }
    for (int i = 0; i < MSX_HELD; i++)
    {
        if (msxHeldKey[i] == 0xFF)
        {
            msxHeldKey[i]   = 0xB5;
            msxHeldUntil[i] = now + MSX_HOLD_US;
            msxKey(0xB5, true);
            return;
        }
    }
}

static void __func_in_RAM(msxKeyByte)(uint8_t b, uint64_t now)
{
    if (NabuMsx2_MenuKey(b))                            // TV/NABU: the MSX's menu, and the keys while it is there.
        return;
    if (b < 0x80)
    {
        uint8_t key = msxAscii[b];
        int     slot = -1;
        if (key == 0xFF)
            return;
        for (int i = 0; i < MSX_HELD; i++)
        {
            if (msxHeldKey[i] == key || (slot < 0 && msxHeldKey[i] == 0xFF))
                slot = i;
            if (msxHeldKey[i] == key)
                break;
        }
        if (slot < 0)
            return;
        msxHeldKey[slot]   = key;
        msxHeldUntil[slot] = now + MSX_HOLD_US;
        msxKey(key, true);
    }
    else if (b < 0x84)
    {
        msxJoyNext = b & 1;                         // Joysticks 1 and 2; 3 and 4 are not fitted.
    }
    else if (b == 0x84)
    {
        msxPaddle(now);
    }
    else if (b >= 0xA0 && b < 0xC0)
    {
        for (int i = 0; i < 5; i++)
            msxKey((uint8_t)(0xB0 + msxJoyNext * 0x10 + msxStick[i]), (b >> i) & 1);
    }
    else if (b >= 0xE0)
    {
        uint8_t key = msxSpecial[b & 0x0F];
        if (key != 0xFF)
            msxKey(key, b < 0xF0);
    }
}

// For the MSX2's menu (NabuMsx2.c), in flash. The keyboard only: no sound, no keys held let go meanwhile.
void __attribute__((noinline)) NabuMSX_MenuPoll(t_Z80CPU *cpu)
{
    if (Z80CPU_readPhysicalIO(cpu, NABU_IO_KBD_CTRL) & 0x02)
        msxKeyByte(Z80CPU_readPhysicalIO(cpu, NABU_IO_KBD_DATA), time_us_64());
}

// All keys and joysticks up: after the menu, which had their releases.
void __attribute__((noinline)) NabuMSX_KeysUp(void)
{
    memset(msxRow, 0xFF, sizeof(msxRow));
    memset(msxJoy, 0xFF, sizeof(msxJoy));
    memset(msxHeldKey, 0xFF, sizeof(msxHeldKey));
}

// A key of the matrix (row << 4 | bit) pressed for a moment, as a key without a release.
void __attribute__((noinline)) NabuMSX_Tap(uint8_t key)
{
    for (int i = 0; i < MSX_HELD; i++)
    {
        if (msxHeldKey[i] == 0xFF)
        {
            msxHeldKey[i]   = key;
            msxHeldUntil[i] = time_us_64() + MSX_HOLD_US;
            msxKey(key, true);
            return;
        }
    }
}

static int8_t sccPcm;                              // Below.
static void sccTimer(t_Z80CPU *cpu, bool on);

// The AY quiet (on), or its volumes back (off); and its address as the MSX had it. ints: the NABU's interrupts off
// meanwhile (an MSX1's: the VDP's).
void __attribute__((noinline)) NabuMSX_Quiet(t_Z80CPU *cpu, bool on, bool ints)
{
    if (ints)
    {
        Z80CPU_writePhysicalIO(cpu, NABU_IO_PSG_ADDR, NABU_PSG_REG_PORTA);
        Z80CPU_writePhysicalIO(cpu, NABU_IO_PSG_DATA, on ? 0 : NABU_INT_VDP);
    }
    if (on)
        sccTimer(cpu, false);                           // What it had to play is gone.
    static uint8_t vol[3];
    for (int i = 0; i < 3; i++)
    {
        Z80CPU_writePhysicalIO(cpu, NABU_IO_PSG_ADDR, (uint8_t)(8 + i));
        if (on)
        {
            vol[i] = Z80CPU_readPhysicalIO(cpu, NABU_IO_PSG_DATA);
            Z80CPU_writePhysicalIO(cpu, NABU_IO_PSG_DATA, 0);
        }
        else
            Z80CPU_writePhysicalIO(cpu, NABU_IO_PSG_DATA, vol[i]);
    }
    if (!on && msxPsgReg < 14)
        Z80CPU_writePhysicalIO(cpu, NABU_IO_PSG_ADDR, msxPsgReg);
    if (!on && sccPcm >= 0)
        sccTimer(cpu, true);
}

void __func_in_RAM(NabuMSX_Idle)(t_Z80CPU *cpu)
{
    if (NabuMsx2_MenuOn)
        NabuMsx2_Menu(cpu);                             // An MSX1's menu (an MSX2's is NabuMsx2_Line's).
    if (!msxOn)
        return;
    uint64_t now = time_us_64();
    if (now - msxPolled < MSX_POLL_US)
        return;
    msxPolled = now;
    if (Z80CPU_readPhysicalIO(cpu, NABU_IO_KBD_CTRL) & 0x02)
    {
        uint8_t b = Z80CPU_readPhysicalIO(cpu, NABU_IO_KBD_DATA);
        if (NabuMenu_HoldLook && NabuMenu_Held(b))
            return;
        msxKeyByte(b, now);
    }
    msxRelease(now);
    msxMoonTick(cpu, now);                          // From flash, as the rest of the MoonSound's.
}

// ---------------------------------------------------------------------------
// Memory
// ---------------------------------------------------------------------------
// A page of the mapper's: the first four are the NABU's own RAM, from its top.
static inline uint32_t msxSegAt(uint32_t seg)
{
    return seg < 4 ? (3 - seg) * MSX_PAGE : seg < 16 ? ((uint32_t)NABU_MSX2_RAM_BANK << 16) + (seg - 4) * MSX_PAGE :
           ((uint32_t)NABU_MSX2_MORE_BANK << 16) + (seg - 16) * MSX_PAGE;
}

uint8_t NabuMSX_Slots(void)
{
    return msxSlots;
}

uint8_t *NabuMSX_Ram(t_Z80CPU *cpu, uint16_t addr)
{
    return &cpu->_z80PSRAM->RAM[msxSegAt(msxSeg[addr >> 14]) + (addr & (MSX_PAGE - 1))];
}

void NabuMSX_SetDisk(bool disk, bool nextor)
{
    msxDiskNext   = disk;
    msxNextorNext = disk && nextor;
}

void NabuMSX_SetBasic(uint32_t len)
{
    msxBasNext = len;
}

// BASIC asks for a line (port 2E). 0: it is in BUF, the program's next one, or RUN. A saved one goes to TXTTAB
// as it is, its lines' links moved there.
#define BAS_BUF             0xF55E
#define BAS_TXTTAB          0xF676
#define BAS_VARTAB          0xF6C2
#define BAS_HPINL           0xFDDB

static uint16_t msxPeekW(t_Z80CPU *cpu, uint16_t a)
{
    return (uint16_t)(*NabuMSX_Ram(cpu, a) | (*NabuMSX_Ram(cpu, (uint16_t)(a + 1)) << 8));
}

static void msxPokeW(t_Z80CPU *cpu, uint16_t a, uint16_t v)
{
    *NabuMSX_Ram(cpu, a)                 = (uint8_t)v;
    *NabuMSX_Ram(cpu, (uint16_t)(a + 1)) = (uint8_t)(v >> 8);
}

static uint8_t msxBasLine(t_Z80CPU *cpu)
{
    const uint8_t *p = NMSX_BAS(cpu);
    uint16_t       buf = BAS_BUF;

    if (msxBasAt == 0 && msxBas > 1 && p[0] == 0xFF)
    {
        uint16_t txt = msxPeekW(cpu, BAS_TXTTAB), at = txt;
        uint32_t i = 1;
        while (i + 1 < msxBas)                          // Line by line, by their links: saved from 8001h.
        {
            uint16_t link = (uint16_t)(p[i] | (p[i + 1] << 8));
            uint32_t end  = (uint32_t)link - 0x8000;
            if (link <= 0x8000 || end < i + 5 || end > msxBas || (uint32_t)at + (end - i) + 2 > 0xF000)
                break;
            msxPokeW(cpu, at, (uint16_t)(at + (end - i)));
            for (uint32_t k = i + 2; k < end; k++)
                *NabuMSX_Ram(cpu, (uint16_t)(at + (k - i))) = p[k];
            at = (uint16_t)(at + (end - i));
            i  = end;
        }
        msxPokeW(cpu, at, 0);
        for (int k = 0; k < 3; k++)                     // VARTAB, ARYTAB, STREND.
            msxPokeW(cpu, (uint16_t)(BAS_VARTAB + k * 2), (uint16_t)(at + 2));
        msxBasAt = msxBas;
    }
    while (msxBasAt < msxBas)                           // A line of text.
    {
        uint32_t end = msxBasAt;
        while (end < msxBas && p[end] != '\r' && p[end] != '\n' && p[end] != 0x1A && p[end] != 0)
            end++;
        uint32_t n = end - msxBasAt < 254 ? end - msxBasAt : 254;
        for (uint32_t k = 0; k < n; k++)
            *NabuMSX_Ram(cpu, (uint16_t)(buf + k)) = p[msxBasAt + k];
        *NabuMSX_Ram(cpu, (uint16_t)(buf + n)) = 0;
        msxBasAt = end < msxBas && p[end] != 0x1A ? end + 1 : msxBas;
        if (n > 0)
            return 0;
    }
    if (msxBasAt == msxBas)
    {
        static const char run[] = "RUN";
        memcpy(NabuMSX_Ram(cpu, buf), run, sizeof(run));
        msxBasAt++;
        return 0;
    }
    *NabuMSX_Ram(cpu, BAS_HPINL) = 0xC9;                // Done: BASIC as it is.
    return 1;
}

static void __func_in_RAM(msxMapWin)(t_Z80CPU *cpu, int win)
{
    uint32_t base;

    switch ((msxSlots >> ((win >> 1) * 2)) & 3)
    {
        case 0:
            base = ((uint32_t)MEMBANK_TYPE_ROM << 24) | ((uint32_t)NABU_MSX_BIOS_BANK << 16) | ((uint32_t)win * MSX_WIN);
            break;
        case 1:
            if (msxWin[win] != MSX_NOWIN)
            {
                uint32_t bank = msxNextor && (msxWin[win] >> 3) ? NABU_MSX2_NEXTOR_BANK : NABU_MSX_CART_BANK + (msxWin[win] >> 3);
                base = ((uint32_t)MEMBANK_TYPE_ROM << 24) | (bank << 16) |
                       ((uint32_t)(msxWin[win] & 7) * MSX_WIN);
                break;
            }
            // fall through
        case 2:                                     // Nothing: the FFs after the BIOS.
            if (msxFmBios && (win >> 1) == 1 && ((msxSlots >> 2) & 3) == 2)
            {
                base = ((uint32_t)MEMBANK_TYPE_ROM << 24) | ((uint32_t)NABU_MSX2_SUB_BANK << 16) | ((uint32_t)win * MSX_WIN);
                break;
            }
            if (msxTwo && win < 2 && ((msxSlots >> ((win >> 1) * 2)) & 3) == 2)
            {
                base = ((uint32_t)MEMBANK_TYPE_ROM << 24) | ((uint32_t)NABU_MSX2_SUB_BANK << 16) | ((uint32_t)win * MSX_WIN);
                break;
            }
            base = ((uint32_t)MEMBANK_TYPE_ROM << 24) | ((uint32_t)NABU_MSX_BIOS_BANK << 16) | 0xE000;
            break;
        default:
            base = ((uint32_t)MEMBANK_TYPE_RAM << 24) | ((uint32_t)NABU_RAM_BANK << 16) | ((uint32_t)win * MSX_WIN);
            if (msxTwo)
            {
                base = ((uint32_t)MEMBANK_TYPE_RAM << 24) | (msxSegAt(msxSeg[win >> 1]) + (uint32_t)(win & 1) * MSX_WIN);
            }
            break;
    }
    for (int i = 0; i < MSX_WIN_BLOCKS; i++)
        cpu->_membankPtr[win * MSX_WIN_BLOCKS + i] = base + (uint32_t)i * MEMORY_BLOCK_SIZE;
}

static void __func_in_RAM(msxSetSlots)(t_Z80CPU *cpu, uint8_t slots)
{
    uint8_t changed = msxSlots ^ slots;

    msxSlots = slots;
    for (int win = 0; win < 8; win++)
    {
        if ((changed >> ((win >> 1) * 2)) & 3)
            msxMapWin(cpu, win);
    }
    msxDiskIn = msxDiskReg && ((slots >> 2) & 3) == 1;
}

static void __func_in_RAM(msxSelect)(t_Z80CPU *cpu, int win, uint16_t page)
{
    page %= msxPages;
    if (msxWin[win] != page)
    {
        msxWin[win] = page;
        msxMapWin(cpu, win);
    }
}

// Konami's are seen in pages 0 and 3 too: 4000 at 0000 and 8000 at C000, or with SCC the other way round.
#define MSX_MIRROR          (msxMapper == MAP_SCC ? 4 : 2)

static void __func_in_RAM(msxSelectKonami)(t_Z80CPU *cpu, int win, uint16_t page)
{
    msxSelect(cpu, win, page);
    msxSelect(cpu, win ^ MSX_MIRROR, page);
}

static void __func_in_RAM(msxMapperWrite)(t_Z80CPU *cpu, uint16_t addr, uint8_t data)
{
    switch (msxMapper)
    {
        case MAP_ASCII8:
            if (addr >= 0x6000 && addr < 0x8000)
                msxSelect(cpu, 2 + ((addr >> 11) & 3), data);
            break;
        case MAP_ASCII16:
            if (addr >= 0x6000 && addr < 0x8000 && (addr & 0x0800) == 0)
            {
                int win = (addr & 0x1000) ? 4 : 2;
                msxSelect(cpu, win, (uint16_t)data * 2);
                msxSelect(cpu, win + 1, (uint16_t)data * 2 + 1);
            }
            break;
        case MAP_KONAMI:
            if (addr >= 0x6000 && addr < 0xC000 && (addr & 0x0800) == 0)
                msxSelectKonami(cpu, addr >> 13, data);
            break;
        case MAP_SCC:
            if (addr >= 0x5000 && addr < 0xC000 && (addr & 0x1800) == 0x1000)
            {
                msxSelectKonami(cpu, addr >> 13, data);
                if (addr >> 11 == 0x12)
                    sccOn = (data & 0x3F) == 0x3F;
            }
            else if (sccOn && (addr & 0xF800) == 0x9800)
            {
                sccWrite(addr, data);
            }
            break;
        default:
            msxXWrite(cpu, addr, data);             // ASCII16-X, from flash: SRAM is full.
            break;
    }
}

static void __func_in_RAM(NabuMSX_writeByte)(void *context, uint16_t address, uint8_t value)
{
    t_Z80CPU *cpu = (t_Z80CPU *)context;

    NabuMSX_Idle(cpu);
    if (msxMapper != MAP_NONE && ((msxSlots >> ((address >> 14) * 2)) & 3) == 1)
        msxMapperWrite(cpu, address, value);
    if (msxDisk && ((msxSlots >> ((address >> 14) * 2)) & 3) == 1)
    {
        if (address == 0x4104)
        {
            msxDiskReg = value & 1;
            msxDiskIn  = msxDiskReg;
            if (msxNextor)                              // Bits 7-5, the other way round.
            {
                uint16_t page = (uint16_t)(((value >> 7) & 1) | ((value >> 5) & 2) | ((value >> 3) & 4));
                msxSelect(cpu, 2, (uint16_t)(page * 2));
                msxSelect(cpu, 3, (uint16_t)(page * 2 + 1));
            }
        }
        else if (NMSX_IS_DISK(address))
        {
            NabuMsx2Disk_Write(cpu, address, value);
        }
        return;
    }
    Z80CPU_writeByte(context, address, value);
}

static uint8_t __func_in_RAM(NabuMSX_readByte)(void *context, uint16_t address)
{
    if (NMSX_IS_DISK(address))
        return NabuMsx2Disk_Read((t_Z80CPU *)context, address);
    return msxSavedRead(context, address);
}

// While the Z80 is halted.
static uint8_t __func_in_RAM(NabuMSX_nop)(void *context, uint16_t address)
{
    NabuMSX_Idle((t_Z80CPU *)context);
#ifndef NABU_HOST
    if (msxTwo)
        NabuMsx2_Run((t_Z80CPU *)context);
#endif
    return msxSavedNop(context, address);
}

// The NABU's vector must not be seen: on an MSX the bus is FF then, RST 38 in mode 0.
static uint8_t __func_in_RAM(NabuMSX_inta)(void *context, uint16_t address)
{
    t_Z80CPU *cpu = (t_Z80CPU *)context;
    uint8_t   im  = cpu->_Z80.im;

    cpu->_Z80.im = 1;                               // No vector is read in this mode.
    (void)msxSavedInta(context, address);
    cpu->_Z80.im = im;
    return 0xFF;
}

bool NabuMSX_On(void)
{
    return msxOn;
}

bool NabuMSX_Two(void)
{
    return msxOn && msxTwo;
}

// An MSX2's Z80: the VDP's time goes on with it.
static uint8_t __func_in_RAM(NabuMSX_fetchOpcode)(void *context, uint16_t address)
{
#ifndef NABU_HOST
    NabuMsx2_Run((t_Z80CPU *)context);
#endif
    return msxSavedFetch(context, address);
}

// ---------------------------------------------------------------------------
// The SCC. A game that plays samples through it writes them into a channel's 32 bytes as the SCC
// goes round them, ahead of it: many in a frame. That channel is played on the AY's channel C,
// its volume as a 4-bit DAC, at the SCC's pace in the Z80's time, a line at a time (228 clocks).
// The lines come in bursts on the chip (none while a frame is sent, then many at once): their levels wait in a
// queue, and a timer plays them evenly, a line's time each; a little slower while the queue is low (the Z80 does not
// keep up), a little faster while it is full.
// ---------------------------------------------------------------------------
#define SCC_STREAM          40              // Writes to a channel's wave in a frame: it is streamed.
#define SCC_LINES           262
static bool        sccOn;                           // 9800-98FF are the SCC's: 3Fh was written to 9000.
static int8_t      sccWave[5][32];
static uint16_t    sccFreq[5];
static uint8_t     sccVol[5], sccKey, sccTest, sccPos[5];
static uint16_t    sccClk[5];
static uint16_t    sccWrites[4], sccLines;
static uint32_t    sccFrames;
static int8_t      sccPcm = -1;                     // The channel that is heard, or none.
static uint8_t     sccSeen, sccQuiet;
#define SCC_RING            2048            // Lines: 130 ms.
#define SCC_AHEAD           640             // 41 ms, more than two frames: before the first, and what it keeps to.
#define SCC_STEP            16285           // A line's time, 1/256 us: PIC_FRAME_US / PIC_TV_LINES.
#define SCC_ALARM           0               // Timer 1's: 1 is SCI's and Another World's, 2 Doom's, 3 the video's.
static uint8_t     sccRing[SCC_RING] __attribute__((section(".psram.msx")));
static volatile uint32_t sccIn, sccOut;             // The lines', the timer's.
static volatile bool     sccGo;                     // It plays.
static uint32_t    sccGaps;                         // So many times there was nothing to play.
static uint8_t     sccLevel;                        // The AY's.
static t_Z80CPU   *sccCpu;
#ifndef NABU_HOST
static uint32_t    sccNext, sccFrac;
static bool        sccIrq;
#else
static uint32_t    sccAcc, sccWait;
static int         sccJit = -1, sccOwed;            // MSX_JITTER: so many lines at once, as on the chip.
static FILE       *sccMade, *sccPlayed;             // MSX_SCCDUMP: the levels made, and as they are played.
#endif

// The AY's levels are 3 dB apart: 15 + 2 log2(amplitude).
static const uint8_t sccLvl[256] =
{
     0,  0,  1,  2,  3,  4,  4,  5,  5,  5,  6,  6,  6,  6,  7,  7,  7,  7,  7,  8,  8,  8,  8,  8,  8,  8,  8,  9,  9,  9,  9,  9,
     9,  9,  9,  9,  9,  9, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11,
    11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12,
    12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 12, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13,
    13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 13, 14, 14, 14, 14, 14, 14, 14, 14,
    14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14,
    14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14, 15, 15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15
};

static void __func_in_RAM(sccWrite)(uint16_t addr, uint8_t data)
{
    unsigned a = addr & 0xFF;

    if (a < 0x80)
    {
        if ((sccTest & 0x40) || ((sccTest & 0x80) && a >= 0x60))
            return;
        sccWave[a >> 5][a & 31] = (int8_t)data;
        if (a >= 0x60)
            sccWave[4][a & 31] = (int8_t)data;      // The 4th and 5th share theirs.
        sccWrites[a >> 5]++;
    }
    else if (a < 0xA0)
    {
        a &= 0x0F;
        if (a < 10)
        {
            int ch = a >> 1;
            if (sccTest & 0x20)
                sccPos[ch] = 0, sccClk[ch] = 0;
            sccFreq[ch] = (a & 1) ? (uint16_t)((sccFreq[ch] & 0xFF) | ((data & 15) << 8)) : (uint16_t)((sccFreq[ch] & 0xF00) | data);
        }
        else if (a < 15)
            sccVol[a - 10] = data & 15;
        else
            sccKey = data;
    }
    else if (a >= 0xC0)
    {
        sccTest = data;
    }
}

static void __func_in_RAM(sccPsg)(t_Z80CPU *cpu, uint8_t reg, uint8_t data)
{
#ifndef NABU_HOST
    uint32_t irqs = save_and_disable_interrupts();  // sccIsr has the AY too, and leaves msxPsgReg's address.
#endif
    Z80CPU_writePhysicalIO(cpu, NABU_IO_PSG_ADDR, reg);
    Z80CPU_writePhysicalIO(cpu, NABU_IO_PSG_DATA, data);
    if (msxPsgReg < 14)
        Z80CPU_writePhysicalIO(cpu, NABU_IO_PSG_ADDR, msxPsgReg);
#ifndef NABU_HOST
    restore_interrupts(irqs);
#endif
}

// The next level to the AY: the time until the one after it.
static uint32_t __func_in_RAM(sccTick)(void)
{
    uint32_t at = sccOut, left = sccIn - at;

    if (!sccGo)
        return SCC_STEP;
    if (left == 0)
    {
        sccGo = false;                              // The level stays; some ahead again first.
        sccGaps++;
        return SCC_STEP;
    }
    uint8_t l = sccRing[at % SCC_RING];
    sccOut = at + 1;
#ifdef NABU_HOST
    if (sccPlayed != NULL)
        fputc(l, sccPlayed);
#endif
    if (l != sccLevel)
    {
        sccLevel = l;
        sccPsg(sccCpu, 10, l);
    }
    return left < SCC_AHEAD / 4 ? SCC_STEP + SCC_STEP / 8 : left < SCC_AHEAD / 2 ? SCC_STEP + SCC_STEP / 16 :
           left > SCC_AHEAD * 2 ? SCC_STEP - SCC_STEP / 16 : SCC_STEP;
}

#ifndef NABU_HOST
static void __func_in_RAM(sccIsr)(void)
{
    timer1_hw->intr = 1u << SCC_ALARM;
    sccFrac += sccTick();
    sccNext += sccFrac >> 8;
    sccFrac &= 255;
    if ((int32_t)(sccNext - timer1_hw->timerawl) < 3)       // Late (a long transfer): on from now.
        sccNext = timer1_hw->timerawl + 3;
    timer1_hw->alarm[SCC_ALARM] = sccNext;
}
#endif

// The timer, with the queue empty; or no more of it. On Core 1.
static void __attribute__((noinline)) sccTimer(t_Z80CPU *cpu, bool on)
{
#ifndef NABU_HOST
    hw_clear_bits(&timer1_hw->inte, 1u << SCC_ALARM);
    timer1_hw->armed = 1u << SCC_ALARM;                     // Disarmed (written 1).
    timer1_hw->intr  = 1u << SCC_ALARM;
#endif
    sccGo    = false;
    sccIn    = sccOut = 0;
    sccLevel = 0xFF;
    sccCpu   = cpu;
#ifndef NABU_HOST
    if (!on)
        return;
    if (!sccIrq)
    {
        irq_set_exclusive_handler(TIMER1_IRQ_0, sccIsr);
        irq_set_enabled(TIMER1_IRQ_0, true);
        sccIrq = true;
    }
    hw_set_bits(&timer1_hw->inte, 1u << SCC_ALARM);
    sccFrac = 0;
    sccNext = timer1_hw->timerawl + 64;
    timer1_hw->alarm[SCC_ALARM] = sccNext;
#else
    (void)on;
    sccAcc  = 0;
    sccWait = SCC_STEP;
    sccOwed = 0;
#endif
}

// Channel C is the SCC's, or the game's again.
static void __func_in_RAM(sccTake)(t_Z80CPU *cpu, int ch)
{
    bool was = sccPcm >= 0;

    if (ch < 0)
        sccTimer(cpu, false);
    sccPcm = (int8_t)ch;
    debugf("NabuMSX: SCC %d, %u Hz, frame %u, %u gaps\r\n", ch, ch >= 0 ? (unsigned)(3579545u / (sccFreq[ch] + 1u)) : 0u, (unsigned)sccFrames,
           (unsigned)sccGaps);
    sccGaps = 0;
    sccPsg(cpu, 7, (uint8_t)((msxPsgMix & 0x3F) | 0x40 | (ch >= 0 ? 0x24 : 0)));
    if (ch < 0)
        sccPsg(cpu, 10, msxPsg10);
    else if (!was)
        sccTimer(cpu, true);
}

static void __func_in_RAM(sccFrame)(t_Z80CPU *cpu)
{
    int best = 0;

    for (int ch = 1; ch < 4; ch++)
        if (sccWrites[ch] > sccWrites[best])
            best = ch;
    if (sccWrites[best] >= SCC_STREAM)
    {
        if (best == 3 && !(sccKey & 0x08) && (sccKey & 0x10))
            best = 4;
        sccQuiet = 0;
        if (sccSeen < 2)
            sccSeen++;
        if (sccSeen >= 2 && sccPcm != best)
            sccTake(cpu, best);
    }
    else
    {
        sccSeen = 0;
        if (sccPcm >= 0 && ++sccQuiet > 4)
            sccTake(cpu, -1);
    }
    memset(sccWrites, 0, sizeof(sccWrites));
    sccFrames++;
}

void __func_in_RAM(NabuMSX_SccLine)(t_Z80CPU *cpu)
{
    if (msxMapper != MAP_SCC || !msxOn)
        return;
    for (int ch = 0; ch < 5; ch++)
    {
        uint32_t f = sccFreq[ch];
        if (f <= 8)
            continue;
        uint32_t clk = sccClk[ch] + 228, n = clk / (f + 1);
        sccClk[ch] = (uint16_t)(clk - n * (f + 1));
        sccPos[ch] = (uint8_t)((sccPos[ch] + n) & 31);
    }
    if (++sccLines >= SCC_LINES)
    {
        sccLines = 0;
        sccFrame(cpu);
    }
    int ch = sccPcm;
    if (ch < 0)
        return;
    int s = ((sccKey >> ch) & 1) && sccFreq[ch] > 8 ? sccWave[ch][sccPos[ch]] * sccVol[ch] / 15 : 0;
    uint32_t in = sccIn;
#ifdef NABU_HOST
    if (sccJit < 0)
    {
        const char *j = getenv("MSX_JITTER"), *d = getenv("MSX_SCCDUMP");
        char        name[300];
        sccJit = j != NULL ? atoi(j) : 0;
        if (d != NULL)
        {
            snprintf(name, sizeof(name), "%s/made.raw", d);
            sccMade = fopen(name, "wb");
            snprintf(name, sizeof(name), "%s/played.raw", d);
            sccPlayed = fopen(name, "wb");
        }
    }
    if (sccMade != NULL)
        fputc(sccLvl[s + 128], sccMade);
    sccRing[(in + (uint32_t)sccOwed) % SCC_RING] = sccLvl[s + 128];
    if (++sccOwed >= sccJit)
    {
        in += (uint32_t)sccOwed;
        sccOwed = 0;
        sccIn   = in;
    }
#else
    if (in - sccOut < SCC_RING)
    {
        sccRing[in % SCC_RING] = sccLvl[s + 128];
        sccIn = ++in;
    }
#endif
    if (!sccGo && in - sccOut >= SCC_AHEAD)
        sccGo = true;
#ifdef NABU_HOST
    for (sccAcc += SCC_STEP; sccAcc >= sccWait; )           // The timer: here a line takes a line's time.
    {
        sccAcc -= sccWait;
        sccWait = sccTick();
    }
#endif
}

// ---------------------------------------------------------------------------
// Ports
// ---------------------------------------------------------------------------
static void __func_in_RAM(msxPsgWrite)(t_Z80CPU *cpu, uint8_t data)
{
    if (msxPsgReg < 11 && msxMoonPsg(cpu, data))
        return;
    switch (msxPsgReg)
    {
        case 7:
            msxPsgMix = data;
            data = (data & 0x3F) | 0x40;            // The NABU's directions: A out, B in.
            if (sccPcm >= 0)
                data |= 0x24;                       // Channel C is the SCC's.
            break;
        case 10:
            msxPsg10 = data;
            if (sccPcm >= 0)
                return;
            break;
        case 14:
            return;
        case 15:
            msxPsg15 = data;
            return;
    }
    if (msxPsgReg < 14)
        Z80CPU_writePhysicalIO(cpu, NABU_IO_PSG_DATA, data);
}

static uint8_t __func_in_RAM(msxPsgRead)(t_Z80CPU *cpu)
{
    switch (msxPsgReg)
    {
        case 7:
            return msxPsgMix;
        case 14:
            return 0x40 | (msxJoy[(msxPsg15 >> 6) & 1] & 0x3F);     // No tape; QWERTY.
        case 15:
            return msxPsg15;
    }
    return msxPsgReg < 14 ? Z80CPU_readPhysicalIO(cpu, NABU_IO_PSG_DATA) : 0xFF;
}

// A digit of the time, as the RP5C01 has them.
static uint8_t msxClock(t_Z80CPU *cpu)
{
    uint64_t t    = NabuMsx2Disk_Time(cpu);
    uint32_t sec  = (uint32_t)(t % 86400), days = (uint32_t)(t / 86400), year = 1970, mon = 0, len;
    static const uint8_t month[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    uint32_t v;

    switch (msxRtcReg)
    {
        case 0: case 1:
            v = sec % 60;
            break;
        case 2: case 3:
            v = sec / 60 % 60;
            break;
        case 4: case 5:
            v = sec / 3600;
            break;
        case 6:
            return (uint8_t)((days + 4) % 7);
        default:
            while (days >= (len = (year & 3) == 0 ? 366 : 365))
            {
                days -= len;
                year++;
            }
            while (days >= (len = month[mon] + (mon == 1 && (year & 3) == 0)))
            {
                days -= len;
                mon++;
            }
            v = msxRtcReg < 9 ? days + 1 : msxRtcReg < 11 ? mon + 1 : (year + 20) % 100;       // From 1980.
            return (uint8_t)(msxRtcReg & 1 ? v % 10 : v / 10);
    }
    return (uint8_t)(msxRtcReg & 1 ? v / 10 : v % 10);
}

// What only an MSX2 has.
static bool __func_in_RAM(msxTwoIO)(t_Z80CPU *cpu, bool read, uint8_t port, uint8_t data, uint8_t *result)
{
    if (port >= 0x98 && port <= 0x9B)
    {
        *result = NabuMsx2_VDP(cpu, read, port & 3, data);
        return true;
    }
    if (port >= 0xFC)
    {
        int page = port & 3;
        if (read)
        {
            *result = (msxDisk ? 0xC0 : 0xF0) | msxSeg[page];
        }
        else if (msxSeg[page] != (data & (msxDisk ? 63 : 15)))
        {
            msxSeg[page] = data & (msxDisk ? 63 : 15);
            msxMapWin(cpu, page * 2);
            msxMapWin(cpu, page * 2 + 1);
        }
        return true;
    }
    if (port == 0x2F && msxDisk)
    {
        *result = NabuMsx2Disk_Dos(cpu, read, data);
        return true;
    }
    if (port == 0xB4)
    {
        if (!read)
            msxRtcReg = data & 15;
        return true;
    }
    if (port == 0xB5)
    {
        if (read && msxDisk && (msxRtcMode & 3) == 0 && msxRtcReg < 13)
            *result = 0xF0 | msxClock(cpu);
        else if (read)
            *result = 0xF0 | (msxRtcReg == 13 ? msxRtcMode : msxRtcReg < 13 ? msxRtc[msxRtcMode & 3][msxRtcReg] : 15);
        else if (msxRtcReg == 13)
            msxRtcMode = data & 15;
        else if (msxRtcReg < 13)
            msxRtc[msxRtcMode & 3][msxRtcReg] = data & 15;
        return true;
    }
    return false;
}

static uint8_t __func_in_RAM(NabuMSX_IO)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t result = 0xFF;

    NabuMSX_Idle(cpu);
    if (msxTwo && msxTwoIO(cpu, read, (uint8_t)addr, data, &result))
        return result;
    if ((addr & 0xFC) == 0x7C || (addr & 0xFC) == 0xC4)  // MSX-MUSIC's and a MoonSound's, if there are.
        return msxMoonIO(read, (uint8_t)addr, data);
    switch (addr & 0xFF)
    {
        case 0x98:
        case 0x99:
            return NabuPC_VDP(cpu, read, (addr & 1) ? NABU_IO_VDP_CTRL : NABU_IO_VDP_DATA, data);

        case 0xA0:
            if (!read)
            {
                msxPsgReg = data & 0x0F;
                if (msxPsgReg < 14)
                    Z80CPU_writePhysicalIO(cpu, NABU_IO_PSG_ADDR, msxPsgReg);
            }
            return result;

        case 0xA1:
            if (!read)
                msxPsgWrite(cpu, data);
            return result;

        case 0xA2:
            return read ? msxPsgRead(cpu) : result;

        case 0x2E:
            if (read && msxBas > 0)
                result = msxBasLine(cpu);
            break;

        case 0x2D:                                      // Not on an MSX: a program done (a screensaver) goes to the menu.
            if (!read && data == 0xA5)
                NabuMenu_Return(cpu);
            break;

        case 0xA8:
            if (read)
                result = msxSlots;
            else
                msxSetSlots(cpu, data);
            break;

        case 0xA9:
            if (read && (msxPortC & 0x0F) < 11)
                result = msxRow[msxPortC & 0x0F];
            break;

        case 0xAA:
            if (read)
                result = msxPortC;
            else
                msxPortC = data;
            break;

        case 0xAB:
            if (!read && (data & 0x80) == 0)
            {
                uint8_t bit = (uint8_t)(1u << ((data >> 1) & 7));
                msxPortC = (data & 1) ? (msxPortC | bit) : (msxPortC & (uint8_t)~bit);
            }
            break;
    }
    VIRTUAL_IO_WAIT(cpu);
    return result;
}

// ---------------------------------------------------------------------------
// Cartridges
// ---------------------------------------------------------------------------
static bool msxHeader(const uint8_t *rom, uint32_t size, uint32_t at)
{
    return size >= at + 16 && rom[at] == 'A' && rom[at + 1] == 'B';
}

// ---------------------------------------------------------------------------
// A MoonSound (NabuMSX_SetMoon): an OPL4, its FM an OPL3's at C4h-C7h, its wave part at 7Eh-7Fh. The FM is heard
// on the AY: once a frame its 18 channels' notes and envelopes (roughly: attack at once, decay, sustain, release)
// are worked out, and the loudest are played as square waves, one of them a bass if there is one, on the AY's
// channels whose volume the game has left at 0. A channel keeps its voice while that is still among the loudest.
// The wave part's registers are kept and it gives its ID, but nothing of it is heard: its samples are the game's,
// and their pitch cannot be told well enough.
// ---------------------------------------------------------------------------
#define MOON_FRAME_US       16667
#define MOON_VOICES         27                      // The OPL3's 18, MSX-MUSIC's 9.
#define MOON_PICK           6                       // The loudest, for the AY's channels to choose from.
#define MOON_QUIET          45.0f                   // dB of attenuation: not heard.
#define MOON_BASS           220.0f                  // Hz: below, a bass.
#define MOON_DT             (1.0f / 60.0f)
#define MOON_STREAM         8                       // The game's volume writes to a channel in a frame: samples.
#define MOON_STREAM_HOLD    30                      // Frames after them that it is still the game's.
enum { MOON_OFF = 0, MOON_DEC, MOON_REL };

typedef struct
{
    bool     on, next;
    uint8_t  waveLatch;
    uint16_t fmLatch;
    uint32_t key, edge;                             // Keyed on now; keyed on since the last frame.
    uint8_t  fm[512], wave[256];
    uint8_t  opll[64], opllLatch;                   // MSX-MUSIC's YM2413.
    uint8_t  flags;                                 // The timers': 40h the first's run out, 20h the second's.
    uint64_t t1At, t2At;                            // When they were started.
    uint8_t  psg[11];                               // The game's AY registers 0-10.
    uint8_t  own;                                   // The AY's channels that are the MoonSound's.
    uint8_t  vw[3], hold[3];                        // The game's volume writes this frame; frames it streamed lately.
    uint8_t  phase[MOON_VOICES], age[MOON_VOICES];
    float    env[MOON_VOICES];                      // dB of attenuation.
    int8_t   follow[3];                             // The voice each AY channel plays, or -1.
    uint16_t per[3];                                // As written: 0xFFFF none.
    uint8_t  lvl[3];
    uint64_t frameAt;
} t_MsxMoon;

static t_MsxMoon msxMoon __attribute__((section(".psram.msx")));    // Not in SRAM, which is full.
static const uint8_t moonSlot[9] = { 0, 1, 2, 8, 9, 10, 16, 17, 18 };

// The YM2413's instruments 1-15, their carriers': flags (20h: held), AR/DR, SL/RR. From openMSX's YM2413Burczynski.cc.
static const uint8_t opllPatch[15][3] = {
    { 0x61, 0x7F, 0x17 }, { 0x41, 0xF4, 0x23 }, { 0x01, 0xF3, 0xF3 }, { 0x61, 0x64, 0x17 }, { 0x21, 0x76, 0x28 },
    { 0x22, 0x71, 0x18 }, { 0x61, 0x80, 0x17 }, { 0x21, 0x90, 0x07 }, { 0x21, 0x65, 0x17 }, { 0x21, 0xA0, 0x07 },
    { 0x01, 0xB4, 0xF4 }, { 0xC1, 0xF4, 0x22 }, { 0x00, 0xF6, 0x44 }, { 0x01, 0xC2, 0x12 }, { 0x01, 0xE4, 0x23 } };

static void msxMoonKey(t_MsxMoon *m, uint32_t bit, bool on)
{
    if (on && !(m->key & bit))
        m->edge |= bit;
    m->key = on ? m->key | bit : m->key & ~bit;
}

bool NabuMSX_Moon(bool next)
{
    return next ? msxMoon.next : msxMoon.on;
}

void NabuMSX_SetMoon(bool on)
{
    msxMoon.next = on;
}

// The MSX2's speed (NabuMsx2.c): its Z80, 1-4 times an MSX's, 0 as fast as the RP2350 goes; its VDP's commands,
// 1-8 times, 0 at once. Here, not in the MSX2's plugin: that is loaded after the menu has set them.
static uint8_t msxSpeedCpu = 1, msxSpeedVdp = 1;

void NabuMSX_SetSpeed(uint8_t cpu, uint8_t vdp)
{
    msxSpeedCpu = cpu;
    msxSpeedVdp = vdp;
}

uint8_t NabuMSX_Speed(bool vdp)
{
    return vdp ? msxSpeedVdp : msxSpeedCpu;
}

// An MSX2's picture by a PICO9918 that is a V9938 (menu.cfg msxpicture=picoz80: not).
static bool msxCard = true;

void NabuMSX_SetCard(bool on)
{
    msxCard = on;
}

bool NabuMSX_Card(void)
{
    return msxCard;
}

static void msxMoonStart(t_Z80CPU *cpu)
{
    bool next = msxMoon.next;

    memset(&msxMoon, 0, sizeof(msxMoon));
    msxMoon.next = next;
    if (next && msxDisk && NabuMsx2Disk_SymbOS(cpu))
    {
        // Its driver uses only the samples, which are not heard, and with no memory for them clears all of its own.
        next = false;
        debugf("NabuMSX: SymbOS: no MoonSound, its sound is the AY's\r\n");
    }
    msxMoon.on   = next;
    for (int c = 0; c < 3; c++)
    {
        msxMoon.follow[c] = -1;
        msxMoon.per[c]    = 0xFFFF;
        msxMoon.lvl[c]    = 0xFF;
    }
    for (int v = 0; v < MOON_VOICES; v++)
        msxMoon.env[v] = 96.0f;
    msxFmBios = next;
    if (next)
        debugf("NabuMSX: a MoonSound and MSX-MUSIC, their FM on the AY\r\n");
}

static uint8_t __attribute__((noinline)) msxMoonIO(bool read, uint8_t port, uint8_t data)
{
    t_MsxMoon *m = &msxMoon;

    if (!m->on)
        return 0xFF;
    switch (port)
    {
        case 0xC4:                                  // Status: the timers', never busy.
        case 0xC6:
            if (!read)
            {
                m->fmLatch = (uint16_t)(data | (port == 0xC6 ? 0x100 : 0));
                return 0xFF;
            }
            {
                uint64_t now = time_us_64();
                uint8_t  ctl = m->fm[4];
                if ((ctl & 0x41) == 0x01 && now - m->t1At >= (uint64_t)(256 - m->fm[2]) * 80)
                    m->flags |= 0x40;
                if ((ctl & 0x22) == 0x02 && now - m->t2At >= (uint64_t)(256 - m->fm[3]) * 320)
                    m->flags |= 0x20;
                return m->flags ? (uint8_t)(m->flags | 0x80) : 0x00;
            }
        case 0xC5:
        case 0xC7:
            if (read)
                return m->fm[m->fmLatch];
            if (m->fmLatch == 4)                    // The timers: 80h clears their flags, else masks and starts.
            {
                if (data & 0x80)                    // Running, they set them again a period on.
                {
                    m->flags = 0;
                    m->t1At  = m->t2At = time_us_64();
                    return 0xFF;
                }
                uint64_t now = time_us_64();
                if ((data & 1) && !(m->fm[4] & 1))
                    m->t1At = now;
                if ((data & 2) && !(m->fm[4] & 2))
                    m->t2At = now;
                m->flags &= (uint8_t)~(data & 0x60);
            }
            m->fm[m->fmLatch] = data;
            if ((m->fmLatch & 0xFF) >= 0xB0 && (m->fmLatch & 0xFF) <= 0xB8)
                msxMoonKey(m, 1u << ((m->fmLatch & 0xFF) - 0xB0 + ((m->fmLatch & 0x100) ? 9 : 0)), (data & 0x20) != 0);
            return 0xFF;
        case 0x7C:                                  // MSX-MUSIC: write only.
            if (!read)
                m->opllLatch = data & 0x3F;
            return 0xFF;
        case 0x7D:
            if (!read)
            {
                m->opll[m->opllLatch] = data;
                if (m->opllLatch >= 0x20 && m->opllLatch <= 0x28)
                    msxMoonKey(m, 1u << (18 + m->opllLatch - 0x20), (data & 0x10) != 0);
            }
            return 0xFF;
        case 0x7E:
            if (!read)
                m->waveLatch = data;
            return 0xFF;
        default:                                    // 7Fh. Register 2: the ID, an OPL4's; 6: no sample memory.
            if (read)
                return m->waveLatch == 2 ? (uint8_t)((m->wave[2] & 0x1F) | 0x20) : m->waveLatch == 6 ? 0xFF : m->wave[m->waveLatch];
            m->wave[m->waveLatch] = data;
            return 0xFF;
    }
}

// The AY's mixer: the game's, with the MoonSound's channels' tones on and their noise off.
static uint8_t msxMoonMix(uint8_t game)
{
    uint8_t out = (uint8_t)((game & 0x3F) | 0x40);

    if (sccPcm >= 0)
        out |= 0x24;
    for (int c = 0; c < 3; c++)
    {
        if ((msxMoon.own >> c) & 1)
            out = (uint8_t)((out & ~(1 << c)) | (8 << c));
    }
    return out;
}

// The game writes the AY's register msxPsgReg (0-10): true if that is done here.
static bool __attribute__((noinline)) msxMoonPsg(t_Z80CPU *cpu, uint8_t data)
{
    t_MsxMoon *m   = &msxMoon;
    uint8_t    reg = msxPsgReg;

    if (!m->on)
        return false;
    m->psg[reg] = data;
    if (reg == 7)
    {
        msxPsgMix = data;
        Z80CPU_writePhysicalIO(cpu, NABU_IO_PSG_DATA, msxMoonMix(data));
        return true;
    }
    if (reg >= 8)
    {
        int c = reg - 8;
        if (m->vw[c] < 255)
            m->vw[c]++;
        if (!((m->own >> c) & 1))
            return false;
        if ((data & 0x1F) == 0 && m->vw[c] <= MOON_STREAM)
            return true;                            // Silent still: ours.
        m->own &= (uint8_t)~(1 << c);               // The game's again, with its tone.
        m->follow[c] = -1;
        m->per[c]    = 0xFFFF;
        m->lvl[c]    = 0xFF;
        sccPsg(cpu, (uint8_t)(c * 2), m->psg[c * 2]);
        sccPsg(cpu, (uint8_t)(c * 2 + 1), m->psg[c * 2 + 1]);
        sccPsg(cpu, 7, msxMoonMix(msxPsgMix));
        return false;
    }
    return (m->own >> (reg >> 1)) & 1;              // A tone of the MoonSound's channel: not the game's.
}

static float msxMoonRate(int r)                     // dB a second: 96 in 39 s at 1, twice as fast each step.
{
    return r == 0 ? 0.0f : 96.0f * (float)(1u << (r - 1)) / 39.28f;
}

static void __attribute__((noinline)) msxMoonTick(t_Z80CPU *cpu, uint64_t now)
{
    t_MsxMoon *m = &msxMoon;

    if (!m->on || now - m->frameAt < MOON_FRAME_US)
        return;
    m->frameAt = now - m->frameAt > 4 * MOON_FRAME_US ? now : m->frameAt + MOON_FRAME_US;

    uint8_t own = 0;
    for (int c = 0; c < 3; c++)
    {
        if (m->vw[c] > MOON_STREAM)
            m->hold[c] = MOON_STREAM_HOLD;
        else if (m->hold[c] > 0)
            m->hold[c]--;
        m->vw[c] = 0;
        if ((m->psg[8 + c] & 0x1F) == 0 && m->hold[c] == 0 && !(c == 2 && sccPcm >= 0))
            own |= (uint8_t)(1 << c);
    }
    if (own != m->own)
    {
        for (int c = 0; c < 3; c++)
        {
            if (((own & ~m->own) >> c) & 1)
            {
                m->follow[c] = -1;
                m->per[c]    = 0xFFFF;
                m->lvl[c]    = 0xFF;
            }
        }
        m->own = own;
        sccPsg(cpu, 7, msxMoonMix(msxPsgMix));
    }

    // The voices: envelope, loudness, pitch.
    float   att[MOON_VOICES], freq[MOON_VOICES];
    int8_t  cand[MOON_VOICES];
    int     n = 0;
    for (int v = 0; v < MOON_VOICES; v++)
    {
        uint32_t bit = 1u << v;
        int      dr, rr, rel, blk;
        uint32_t fnum;
        float    sl, tl, f;
        bool     sus;
        if (v < 18)
        {
            uint16_t a   = v >= 9 ? 0x100 : 0;
            int      c   = v % 9;
            uint16_t car = (uint16_t)(a + moonSlot[c] + 3);
            dr   = m->fm[car + 0x60] & 15;
            rr   = rel = m->fm[car + 0x80] & 15;
            sl   = (m->fm[car + 0x80] >> 4) == 15 ? 93.0f : (float)((m->fm[car + 0x80] >> 4) * 3);
            sus  = (m->fm[car + 0x20] & 0x20) != 0;
            fnum = m->fm[a + 0xA0 + c] | ((m->fm[a + 0xB0 + c] & 3) << 8);
            blk  = (m->fm[a + 0xB0 + c] >> 2) & 7;
            tl   = (float)(m->fm[car + 0x40] & 0x3F) * 0.75f;
            if (m->fm[a + 0xC0 + c] & 1)            // Both operators heard: the louder.
            {
                float tm = (float)(m->fm[a + moonSlot[c] + 0x40] & 0x3F) * 0.75f;
                if (tm < tl)
                    tl = tm;
            }
            f = (float)fnum * 49716.0f / (float)(1u << (20 - blk));
        }
        else                                        // MSX-MUSIC: its instrument's envelope, its volume 3 dB a step.
        {
            int      c    = v - 18;
            uint8_t  inst = m->opll[0x30 + c] >> 4, ctl = m->opll[0x20 + c];
            const uint8_t *p = inst ? opllPatch[inst - 1] : NULL;
            uint8_t  slrr = p ? p[2] : m->opll[7];
            if ((m->opll[0x0E] & 0x20) && c >= 6)   // The drums': not on the AY.
            {
                m->phase[v] = MOON_OFF;
                continue;
            }
            dr   = (p ? p[1] : m->opll[5]) & 15;
            rr   = slrr & 15;
            sl   = (slrr >> 4) == 15 ? 93.0f : (float)((slrr >> 4) * 3);
            sus  = ((p ? p[0] : m->opll[1]) & 0x20) != 0;
            rel  = (ctl & 0x20) ? 5 : sus ? rr : 7; // Released: the sustain pedal's, a held tone's own, else 7.
            fnum = m->opll[0x10 + c] | ((ctl & 1) << 8);
            blk  = (ctl >> 1) & 7;
            tl   = (float)(m->opll[0x30 + c] & 15) * 3.0f;
            f    = (float)fnum * 49716.0f / (float)(1u << (19 - blk));
        }
        if (m->edge & bit)
        {
            m->env[v]   = 0.0f;
            m->phase[v] = MOON_DEC;
            m->age[v]   = 0;
        }
        if (!(m->key & bit) && m->phase[v] == MOON_DEC)
            m->phase[v] = MOON_REL;
        if (m->phase[v] == MOON_OFF)
            continue;

        if (m->age[v] < 255)
            m->age[v]++;
        if (m->phase[v] == MOON_DEC)
        {
            if (m->env[v] < sl)
            {
                m->env[v] += msxMoonRate(dr) * MOON_DT;
                if (m->env[v] > sl)
                    m->env[v] = sl;
            }
            else if (!sus)
            {
                m->env[v] += msxMoonRate(rr) * MOON_DT;
            }
        }
        else
        {
            m->env[v] += msxMoonRate(rel) * MOON_DT;
        }
        if (m->env[v] >= 96.0f)
        {
            m->env[v] = 96.0f;
            if (!(m->key & bit))
            {
                m->phase[v] = MOON_OFF;
                continue;
            }
        }

        att[v]  = m->env[v] + tl;
        freq[v] = f;
        if (att[v] < MOON_QUIET && freq[v] > 30.0f && freq[v] < 8000.0f)
        {
            int k = n++;                            // By loudness.
            while (k > 0 && att[cand[k - 1]] > att[v])
            {
                cand[k] = cand[k - 1];
                k--;
            }
            cand[k] = (int8_t)v;
        }
    }
    m->edge = 0;
    if (n > MOON_PICK)
        n = MOON_PICK;

    // The AY's channels: their voices kept while among the loudest, then a bass, then the loudest.
    int8_t pick[3] = { -1, -1, -1 };
    bool   used[MOON_PICK] = { false };
    bool   bass = false;
    for (int c = 0; c < 3; c++)
    {
        if (!((own >> c) & 1) || m->follow[c] < 0)
            continue;
        for (int k = 0; k < n; k++)
        {
            if (!used[k] && cand[k] == m->follow[c])
            {
                used[k] = true;
                pick[c] = cand[k];
                bass   |= freq[cand[k]] < MOON_BASS;
            }
        }
    }
    for (int c = 0; c < 3; c++)
    {
        if (!((own >> c) & 1) || pick[c] >= 0)
            continue;
        int best = -1;
        for (int k = 0; k < n && best < 0; k++)
        {
            if (!used[k] && !bass && freq[cand[k]] < MOON_BASS)
                best = k;
        }
        for (int k = 0; k < n && best < 0; k++)
        {
            if (!used[k])
                best = k;
        }
        if (best >= 0)
        {
            used[best] = true;
            pick[c]    = cand[best];
            bass      |= freq[cand[best]] < MOON_BASS;
        }
    }
    for (int c = 0; c < 3; c++)
    {
        if (!((own >> c) & 1))
            continue;
        m->follow[c] = pick[c];
        uint16_t per = m->per[c];
        uint8_t  lvl = 0;
        if (pick[c] >= 0)
        {
            float p = 1789773.0f / 16.0f / freq[pick[c]] + 0.5f;
            per = (uint16_t)(p < 1.0f ? 1 : p > 4095.0f ? 4095 : (int)p);
            float l = 15.0f - att[pick[c]] / 3.0f + 0.5f;
            lvl = (uint8_t)(l < 0.0f ? 0 : l > 15.0f ? 15 : (int)l);
        }
        if (per != m->per[c])
        {
            m->per[c] = per;
            sccPsg(cpu, (uint8_t)(c * 2), (uint8_t)per);
            sccPsg(cpu, (uint8_t)(c * 2 + 1), (uint8_t)(per >> 8));
        }
        if (lvl != m->lvl[c])
        {
            m->lvl[c] = lvl;
            sccPsg(cpu, (uint8_t)(8 + c), lvl);
        }
    }
}

// ---------------------------------------------------------------------------
// ASCII16-X, as openMSX's RomAscii16X: two banks of 16K, numbers of 12 bits; the first at 4000h and C000h, the
// second at 8000h and 0000h. A write at xx00-xxFF of 6000h-6FFFh (and of A000h, E000h, 2000h) sets the first's to
// (xx & 0Fh) << 8 | value, of 7000h-7FFFh (B000h, F000h, 3000h) the second's. The ROM is an AMD flash, an S29GL064S
// of 8M (8K sectors in its first 64K, then 64K), and every write goes to it too: games program it and erase it,
// to save. That is done at once, and kept until the next game.
//
// A file over 4M is kept packed (NabuMSX_LoadBig) in the cartridge's 4M: the page table, the slot table, the
// packed pages (LZ4's block format), the cache of 16K slots, and from the top down the pages that did not pack.
// A bank's page is unpacked into a slot as it is selected; the slot that has not been used for longest (a clock)
// is taken, never the other bank's, nor one that has been written to.
// ---------------------------------------------------------------------------
#define MSX_X_PAGES         512                     // The flash: 8M.
#define MSX_X_SLOTTAB       0x0800                  // After the page table, 4 bytes a page.
#define MSX_X_STORE         0x0A00                  // After the slot table, 2 bytes a slot.
#define MSX_X_MAXSLOTS      255
#define MSX_X_MINSLOTS      8
#define MSX_X_PACKED        (MSX_PAGE - 1024)       // A page packed to more is kept as it is.
#define MSX_X_FILL          0u                      // Page table: bits 31-30 how the page is kept, 29-22 its slot + 1,
#define MSX_X_RAW           1u                      // 21-0 the byte it is all of, its 8K page in the cartridge's
#define MSX_X_LZ            2u                      // banks, or where it is packed.
#define MSX_X_SLOTOF        (0xFFu << 22)
#define MSX_X_FREE          0x8000                  // Slot table: the page in it, or none; used lately; written to.
#define MSX_X_PIN           0x4000
#define MSX_X_USED          0x2000
#define MSX_X_PAGEOF        0x03FF

typedef struct
{
    uint8_t  *cart;
    uint16_t bank[2];
    uint16_t slots, hand, slotWin;                  // slotWin: the 8K page of the cartridge's banks of slot 0.
    uint16_t left;                                  // Bytes still to come of a buffered program.
    uint8_t  flash;                                 // Where in a command it is.
    bool     big;                                   // Packed.
} t_MsxX;

static t_MsxX msxX __attribute__((section(".psram.msx")));    // Not in SRAM, which is full.

static void msxXUnpack(uint8_t *to, const uint8_t *from)
{
    uint8_t *end = to + MSX_PAGE;

    while (to < end)
    {
        uint8_t  t = *from++;
        uint32_t n = t >> 4, b;
        if (n == 15)
        {
            do { b = *from++; n += b; } while (b == 255);
        }
        if (n > (uint32_t)(end - to))
            n = (uint32_t)(end - to);
        memcpy(to, from, n);
        to   += n;
        from += n;
        if (to >= end)
            break;
        uint32_t off = from[0] | (from[1] << 8);
        from += 2;
        n = t & 15;
        if (n == 15)
        {
            do { b = *from++; n += b; } while (b == 255);
        }
        n += 4;
        if (n > (uint32_t)(end - to))
            n = (uint32_t)(end - to);
        const uint8_t *m = to - off;
        while (n-- > 0)
            *to++ = *m++;
    }
}

// The 8K page of the cartridge's banks where page bank of the flash is, unpacked if it must be. pin: it is to be written.
static uint16_t msxXWin(uint16_t bank, bool pin)
{
    if (!msxX.big)
        return (uint16_t)(bank * 2);                // msxSelect takes it modulo the size.

    uint32_t *tab  = (uint32_t *)msxX.cart;
    uint16_t *st   = (uint16_t *)(msxX.cart + MSX_X_SLOTTAB);
    uint16_t page  = bank & (MSX_X_PAGES - 1);
    uint32_t e     = tab[page];
    uint32_t s;

    if ((e >> 30) == MSX_X_RAW)
        return (uint16_t)(e & 0x3FFFFF);
    if ((e & MSX_X_SLOTOF) != 0)
    {
        s = ((e & MSX_X_SLOTOF) >> 22) - 1;
    }
    else
    {
        uint16_t k0 = msxX.bank[0] & (MSX_X_PAGES - 1), k1 = msxX.bank[1] & (MSX_X_PAGES - 1);
        for (uint32_t tries = 0; ; tries++)
        {
            uint32_t h = msxX.hand;
            uint16_t o = st[h];
            msxX.hand = (uint16_t)(h + 1 < msxX.slots ? h + 1 : 0);
            if ((o & MSX_X_FREE) == 0)
            {
                uint16_t op = o & MSX_X_PAGEOF;
                if (op == k0 || op == k1)
                    continue;                       // Seen now. There are 8 slots at least.
                if (tries < 3u * msxX.slots && (o & MSX_X_PIN) != 0)
                    continue;
                if (tries < 3u * msxX.slots && (o & MSX_X_USED) != 0)
                {
                    st[h] = o & ~MSX_X_USED;
                    continue;
                }
                tab[op] &= ~MSX_X_SLOTOF;
            }
            s = h;
            break;
        }
        uint8_t *to = msxX.cart + (uint32_t)(msxX.slotWin + s * 2) * MSX_WIN;
        if ((e >> 30) == MSX_X_LZ)
            msxXUnpack(to, msxX.cart + (e & 0x3FFFFF));
        else
            memset(to, (uint8_t)e, MSX_PAGE);
        tab[page] = e | ((s + 1) << 22);
        st[s]     = page;
    }
    st[s] |= MSX_X_USED | (pin ? MSX_X_PIN : 0);
    return (uint16_t)(msxX.slotWin + s * 2);
}

static void msxXMap(t_Z80CPU *cpu, int i)
{
    uint16_t w   = msxXWin(msxX.bank[i], false);
    int      win = i ? 4 : 2;

    msxSelect(cpu, win, w);
    msxSelect(cpu, win + 1, (uint16_t)(w + 1));
    msxSelect(cpu, win ^ 4, w);
    msxSelect(cpu, (win ^ 4) + 1, (uint16_t)(w + 1));
}

static uint8_t *msxXFlashAt(uint32_t fa)
{
    if (!msxX.big)
        return msxX.cart + fa % ((uint32_t)msxPages * MSX_WIN);
    return msxX.cart + (uint32_t)msxXWin((uint16_t)(fa >> 14), true) * MSX_WIN + (fa & (MSX_PAGE - 1));
}

static void msxXErase(uint32_t fa)
{
    uint32_t size = (fa & 0x7FFFFF) < 0x10000 ? 0x2000 : 0x10000;

    fa &= ~(size - 1);
    for (uint32_t at = 0; at < size; at += MSX_PAGE)
        memset(msxXFlashAt(fa + at), 0xFF, size < MSX_PAGE ? size : MSX_PAGE);
}

// The flash's commands: AAh at AAAh, 55h at 554h (as words 555h, 2AAh), then A0h and a byte to program; 80h, AAh, 55h,
// and 30h at the sector to erase; 25h at the sector, a count less one and that many bytes, 29h. Anything else: reset.
static void msxXFlash(uint32_t fa, uint8_t v)
{
    uint32_t a = fa & 0xFFE;
    uint8_t  s = msxX.flash;

    msxX.flash = 0;
    switch (s)
    {
        case 0:
        case 3:
            if (v == 0xAA && a == 0xAAA)
                msxX.flash = (uint8_t)(s + 1);
            break;
        case 1:
        case 4:
            if (v == 0x55 && a == 0x554)
                msxX.flash = (uint8_t)(s + 1);
            break;
        case 2:
            msxX.flash = v == 0xA0 ? 6 : v == 0x80 ? 3 : v == 0x25 ? 7 : 0;
            break;
        case 5:
            if (v == 0x30)
                msxXErase(fa);
            break;
        case 6:
            *msxXFlashAt(fa) &= v;
            break;
        case 7:
            msxX.left  = (uint16_t)(v + 1);
            msxX.flash = 8;
            break;
        case 8:
            *msxXFlashAt(fa) &= v;
            msxX.flash = --msxX.left > 0 ? 8 : 9;
            break;
        default:                                    // 9: 29h.
            break;
    }
}

static void __attribute__((noinline)) msxXWrite(t_Z80CPU *cpu, uint16_t addr, uint8_t data)
{
    if (msxMapper != MAP_ASCII16X)
        return;
    msxXFlash(((uint32_t)msxX.bank[((addr >> 14) & 1) ^ 1] << 14) | (addr & 0x3FFF), data);
    if ((addr & 0x3FFF) >= 0x2000)
    {
        int i = (addr >> 12) & 1;
        msxX.bank[i] = (uint16_t)((addr & 0x0F00) | data);
        msxXMap(cpu, i);
    }
}

static bool msxIsX(const uint8_t *rom, uint32_t size)
{
    return size > NMSX2_CART_MAX || (size >= 24 && memcmp(rom + 16, "ASCII16X", 8) == 0);
}

// The cartridge of size bytes is an ASCII16-X's.
static void msxXInsert(t_Z80CPU *cpu, uint32_t size)
{
    msxX.cart    = NMSX_CART(cpu);
    msxX.bank[0] = 0;
    msxX.bank[1] = 1;
    msxX.flash   = 0;
    msxX.big     = size > NMSX2_CART_MAX;
    msxMapper    = MAP_ASCII16X;
    for (int i = 0; i < 8; i++)
        msxWin[i] = MSX_NOWIN;
    if (msxX.big)
    {
        uint32_t *tab = (uint32_t *)msxX.cart;
        uint16_t *st  = (uint16_t *)(msxX.cart + MSX_X_SLOTTAB);
        msxPages = (uint16_t)(NMSX2_CART_MAX / MSX_WIN);
        for (uint32_t s = 0; s < msxX.slots; s++)   // What was written stays, over a reset.
        {
            if ((st[s] & (MSX_X_FREE | MSX_X_PIN)) == 0)
            {
                tab[st[s] & MSX_X_PAGEOF] &= ~MSX_X_SLOTOF;
                st[s] = MSX_X_FREE;
            }
        }
        msxX.hand = 0;
    }
    else
    {
        uint32_t padded = (size + MSX_PAGE - 1) & ~(uint32_t)(MSX_PAGE - 1);
        memset(msxX.cart + size, 0xFF, padded - size);
        msxPages = (uint16_t)(padded / MSX_WIN);
    }
    msxXMap(cpu, 0);
    msxXMap(cpu, 1);
}

// LZ4's block format, greedy: the bytes, or 0 if they would be over max.
static uint32_t msxXSeq(uint8_t *to, uint32_t o, uint32_t max, const uint8_t *lit, uint32_t n, uint32_t m, uint32_t off)
{
    uint32_t ml = m > 0 ? m - 4 : 0;

    if (o + 1 + n / 255 + 1 + n + 2 + ml / 255 + 1 > max)
        return 0;
    to[o++] = (uint8_t)(((n < 15 ? n : 15) << 4) | (m > 0 ? (ml < 15 ? ml : 15) : 0));
    if (n >= 15)
    {
        uint32_t r = n - 15;
        for (; r >= 255; r -= 255)
            to[o++] = 255;
        to[o++] = (uint8_t)r;
    }
    memcpy(to + o, lit, n);
    o += n;
    if (m > 0)
    {
        to[o++] = (uint8_t)off;
        to[o++] = (uint8_t)(off >> 8);
        if (ml >= 15)
        {
            uint32_t r = ml - 15;
            for (; r >= 255; r -= 255)
                to[o++] = 255;
            to[o++] = (uint8_t)r;
        }
    }
    return o;
}

static uint32_t msxXPack(uint8_t *to, uint32_t max, const uint8_t *from, uint16_t *hash)
{
    uint32_t i = 0, anchor = 0, o = 0;

    while (i + 4 <= MSX_PAGE)
    {
        uint32_t v;
        memcpy(&v, from + i, 4);
        uint32_t k = (v * 2654435761u) >> 20;
        uint32_t c = hash[k];                       // Left from before, it may be anything: it is checked.
        hash[k] = (uint16_t)i;
        if (c < i && memcmp(from + c, from + i, 4) == 0)
        {
            uint32_t m = 4;
            while (i + m < MSX_PAGE && from[c + m] == from[i + m])
                m++;
            o = msxXSeq(to, o, max, from + anchor, i - anchor, m, i - c);
            if (o == 0)
                return 0;
            i     += m;
            anchor = i;
        }
        else
        {
            i++;
        }
    }
    if (anchor < MSX_PAGE)
        o = msxXSeq(to, o, max, from + anchor, MSX_PAGE - anchor, 0, 0);
    return o;
}

typedef struct
{
    uint32_t    got, size, store, raw;
    const char *err;
} t_MsxXLoad;

static void msxXKeep(t_MsxXLoad *l, uint32_t page, const uint8_t *stage)
{
    uint32_t *tab = (uint32_t *)msxX.cart;

    if (page == 0 && (stage[0] != 'A' || stage[1] != 'B'))  // Over 4M, no other mapper reaches: not all say ASCII16X at 10h.
        l->err = "Not an MSX ROM";
    if (l->err != NULL || page >= MSX_X_PAGES)
        return;

    uint32_t i = 1;
    while (i < MSX_PAGE && stage[i] == stage[0])
        i++;
    if (i == MSX_PAGE)
    {
        tab[page] = (MSX_X_FILL << 30) | stage[0];
        return;
    }
    uint32_t room = l->raw - l->store;
    uint32_t n    = msxXPack(msxX.cart + l->store, room < MSX_X_PACKED ? room : MSX_X_PACKED, stage, (uint16_t *)(stage + MSX_PAGE));
    if (n > 0)
    {
        tab[page] = (MSX_X_LZ << 30) | l->store;
        l->store += n;
        return;
    }
    if (room < MSX_PAGE)
    {
        l->err = "File too big, even packed";
        return;
    }
    l->raw -= MSX_PAGE;
    memcpy(msxX.cart + l->raw, stage, MSX_PAGE);
    tab[page] = (MSX_X_RAW << 30) | (l->raw / MSX_WIN);
}

static void msxXChunk(void *ctx, void *cfg, int pos, char *buf, int len)
{
    t_MsxXLoad *l     = (t_MsxXLoad *)ctx;
    uint8_t    *stage = (uint8_t *)cfg;

    (void)pos;
    while (len > 0 && l->got < l->size)
    {
        uint32_t at = l->got & (MSX_PAGE - 1), n = MSX_PAGE - at;
        if (n > (uint32_t)len)
            n = (uint32_t)len;
        if (n > l->size - l->got)
            n = l->size - l->got;
        memcpy(stage + at, buf, n);
        buf    += n;
        len    -= (int)n;
        l->got += n;
        at      = l->got & (MSX_PAGE - 1);
        if (at == 0 || l->got == l->size)
        {
            if (at != 0)
                memset(stage + at, 0xFF, MSX_PAGE - at);
            msxXKeep(l, (l->got - 1) / MSX_PAGE, stage);
        }
    }
}

const char *NabuMSX_LoadBig(t_Z80CPU *cpu, const char *path, uint32_t size)
{
    t_MsxXLoad l     = { 0, size, MSX_X_STORE, NMSX2_CART_MAX, NULL };
    uint8_t   *stage = &cpu->_z80PSRAM->RAM[NABU_MSX2_RAM_BANK * MEMORY_PAGE_SIZE];   // 16K and the hash's 8K: not the MSX2's RAM yet.
    uint32_t  *tab;
    uint16_t  *st;

    if (size <= NMSX2_CART_MAX || size > NMSX2_FILE_MAX)
        return "File too big (8M limit)";
    msxX.cart  = NMSX_CART(cpu);
    msxX.slots = 0;
    tab = (uint32_t *)msxX.cart;
    st  = (uint16_t *)(msxX.cart + MSX_X_SLOTTAB);
    for (int p = 0; p < MSX_X_PAGES; p++)
        tab[p] = (MSX_X_FILL << 30) | 0xFF;         // The flash after the file: erased.
    if (ESP_readFile(path, &l, stage, msxXChunk, NULL, 0, false, 0) != (int)size || l.got != size)
        return l.err != NULL ? l.err : "Cannot read the file";
    if (l.err != NULL)
        return l.err;

    uint32_t at    = (l.store + MSX_PAGE - 1) & ~(uint32_t)(MSX_PAGE - 1);
    uint32_t slots = at < l.raw ? (l.raw - at) / MSX_PAGE : 0;
    if (slots < MSX_X_MINSLOTS)
        return "File too big, even packed";
    msxX.slots   = (uint16_t)(slots < MSX_X_MAXSLOTS ? slots : MSX_X_MAXSLOTS);
    msxX.slotWin = (uint16_t)(at / MSX_WIN);
    msxX.hand    = 0;
    for (uint32_t s = 0; s < msxX.slots; s++)
        st[s] = MSX_X_FREE;
    debugf("NabuMSX: %uK packed in %uK, %uK as it was, a cache of %u x 16K\r\n", (unsigned)(size >> 10),
           (unsigned)((l.store - MSX_X_STORE) >> 10), (unsigned)((NMSX2_CART_MAX - l.raw) >> 10), (unsigned)msxX.slots);
    return NULL;
}

bool NabuMSX_IsCart(const uint8_t *rom, uint32_t size, bool two)
{
    return size <= (two ? NMSX2_CART_MAX : NMSX_CART_MAX) && (msxHeader(rom, size, 0) || msxHeader(rom, size, 0x4000));
}

// By where the code writes its page numbers, LD (nnnn),A: the most often, then to the most registers.
static t_MsxMapper msxGuessMapper(const uint8_t *rom, uint32_t size)
{
    static const uint16_t regs[MAP_ASCII16 + 1][4] =
    {
        { 0 }, { 0x5000, 0x7000, 0x9000, 0xB000 }, { 0x6000, 0x4000, 0x8000, 0xA000 },
        { 0x6000, 0x6800, 0x7000, 0x7800 }, { 0x6000, 0x7000, 0x77FF, 0 },
    };
    int hits[MAP_ASCII16 + 1] = { 0 }, seen[MAP_ASCII16 + 1] = { 0 };
    int best = MAP_NONE;

    for (uint32_t i = 0; i + 2 < size; i++)
    {
        uint16_t addr = rom[i + 1] | (rom[i + 2] << 8);
        if (rom[i] != 0x32 || addr < 0x4000)
            continue;
        for (int m = MAP_SCC; m <= MAP_ASCII16; m++)
        {
            for (int n = 0; n < 4; n++)
            {
                if (addr == regs[m][n])
                {
                    hits[m]++;
                    seen[m] |= 1 << n;
                }
            }
        }
    }
    if (hits[MAP_ASCII8])
        hits[MAP_ASCII8]--;                         // It shares the most addresses.
    if (size <= 0xC000)                             // No power of 2: not ASCII16.
        hits[MAP_ASCII16] = 0;
    for (int m = MAP_SCC; m <= MAP_ASCII16; m++)
    {
        if (hits[m] == 0)
            continue;
        hits[m] = hits[m] * 8 + __builtin_popcount((unsigned)seen[m]);
        if (best == MAP_NONE || hits[m] >= hits[best])
            best = m;
    }
    return best == MAP_NONE && size > 0xC000 ? MAP_ASCII8 : (t_MsxMapper)best;
}

static void msxInsert(uint8_t *rom, uint32_t size)
{
    uint32_t padded = (size + MSX_WIN - 1) & ~(uint32_t)(MSX_WIN - 1);

    memset(rom + size, 0xFF, padded - size);
    msxPages  = (uint16_t)(padded / MSX_WIN);
    msxMapper = MAP_NONE;
    for (int i = 0; i < 8; i++)
        msxWin[i] = MSX_NOWIN;

    bool low = msxHeader(rom, size, 0);             // Else the header is at 4000h: it starts at page 0.
    if (size > 0x10000 || (size >= 0xC000 && low))  // A few of 48K, too, have one.
        msxMapper = msxGuessMapper(rom, size);
    if (msxMapper != MAP_NONE)
    {
        for (int i = 2; i < 6; i++)
        {
            msxWin[i] = msxMapper == MAP_ASCII8 ? 0 : msxMapper == MAP_ASCII16 ? (i & 1) : (uint16_t)((i - 2) % msxPages);
            if (msxMapper == MAP_KONAMI || msxMapper == MAP_SCC)
                msxWin[i ^ MSX_MIRROR] = msxWin[i];
        }
        return;
    }

    int first = low ? 2 : 0;
    if (low && padded <= MSX_PAGE)
    {
        uint16_t entry = rom[2] | (rom[3] << 8);
        if (entry == 0)
            entry = rom[8] | (rom[9] << 8);         // BASIC program.
        if (entry >= 0x8000 && entry < 0xC000)
            first = 4;
    }
    for (int i = 0; i < msxPages && first + i < 8; i++)
        msxWin[first + i] = (uint16_t)i;
    if (msxPages == 1)
        msxWin[first + 1] = 0;                      // 8K are seen twice.
}

// ---------------------------------------------------------------------------
// Start and stop
// ---------------------------------------------------------------------------
static void msxFlush(void)
{
    __dsb();
    xip_cache_clean_all();                          // As in NabuPC_Init.
}

void NabuMSX_Start(t_Z80CPU *cpu, uint32_t size, bool ownBios, bool two)
{
    uint8_t *bios = NMSX_BIOS(cpu);

    if (msxOn)
        return;
    msxTwo  = two;
    msxDisk = two && msxDiskNext;
    msxNextor = msxDisk && msxNextorNext;
    msxDiskNext = msxNextorNext = msxDiskReg = msxDiskIn = false;
    msxBas      = msxBasNext;
    msxBasNext  = msxBasAt = 0;
    if (two && !msxNextor && msxIsX(NMSX_CART(cpu), size))
        msxXInsert(cpu, size);
    else
        msxInsert(NMSX_CART(cpu), msxNextor ? 0x4000 : size);
    if (msxNextor)                                      // Its first page at 4000h, nothing at 8000h.
    {
        memmove(&cpu->_z80PSRAM->RAM[NABU_MSX2_NEXTOR_BANK * MEMORY_PAGE_SIZE], NMSX_CART(cpu) + MEMORY_PAGE_SIZE, MEMORY_PAGE_SIZE);
        msxPages = (uint16_t)(size / MSX_WIN);
        for (int i = 0; i < 8; i++)
            msxWin[i] = i == 2 || i == 3 ? (uint16_t)(i - 2) : MSX_NOWIN;
    }
    memset(bios + NMSX_BIOS_SIZE, 0xFF, MEMORY_PAGE_SIZE - NMSX_BIOS_SIZE);
    if (!ownBios && two)
    {
        memcpy(bios, msx2BiosMain, sizeof(msx2BiosMain));
        memcpy(bios + NMSX_BIOS_SIZE, msx2BiosLogo, sizeof(msx2BiosLogo));
        memcpy(NMSX2_SUB(cpu), msx2BiosSub, sizeof(msx2BiosSub));
    }
    else if (!ownBios)
    {
        memcpy(bios, msxBiosMain, sizeof(msxBiosMain));
        memcpy(bios + NMSX_BIOS_SIZE, msxBiosLogo, sizeof(msxBiosLogo));
    }
    // The VDP's frames are the NABU's, 60 Hz: so the BIOS says, and so does R9 as the sub ROM sets it first
    // (RG9SAV, which games look at). A European one's 50 Hz has 313 lines, and a line interrupt that a game
    // puts below the 262nd would never come (RoboCop's samples).
    bios[0x2B] &= 0x7F;
    if (two)
    {
        // The VDP is a V9958 (NabuMsx2.c): an MSX2's BIOS says it is an MSX2+, as games that need one look.
        if (bios[0x2D] == 1)
            bios[0x2D] = 2;

        // LD HL,regs  LD DE,RG0SAV  LD BC,8  LDIR  LD DE,RG8SAV  LD BC,16  LDIR
        static const uint8_t init[] = { 0x11, 0xDF, 0xF3, 0x01, 0x08, 0x00, 0xED, 0xB0, 0x11, 0xE7, 0xFF, 0x01, 0x10, 0x00, 0xED, 0xB0 };
        uint8_t *sub = NMSX2_SUB(cpu);
        for (uint32_t i = 3; i + sizeof(init) <= NMSX2_SUB_SIZE; i++)
        {
            if (sub[i - 3] != 0x21 || memcmp(&sub[i], init, sizeof(init)) != 0)
                continue;
            uint32_t regs = (uint32_t)(sub[i - 2] | (sub[i - 1] << 8));
            if (regs < NMSX2_SUB_SIZE - 9)
                sub[regs + 9] &= (uint8_t)~0x02;
            break;
        }
    }
    memset(&cpu->_z80PSRAM->RAM[NABU_RAM_BANK * MEMORY_PAGE_SIZE], 0, 0xF000);

    if (two)
    {
        memset(&cpu->_z80PSRAM->RAM[NABU_MSX2_RAM_BANK * MEMORY_PAGE_SIZE], 0, 3 * MEMORY_PAGE_SIZE);
        NabuConsole_HideInt(true);
    }
    for (int bank = NABU_MSX_BIOS_BANK; bank < (two ? MEMORY_ATTR_BANKS : NABU_MSX_CART_BANK + NABU_MSX_CART_BANKS); bank++)   // An MSX2's from 64 on have none.
    {
        for (int blk = 0; blk < MEMORY_PAGE_BLOCKS; blk++)
            cpu->_memAttr[bank][blk].tCycSync = !two;
    }
    msxRamSync = cpu->_memAttr[NABU_RAM_BANK][0].tCycSync;
    for (int blk = 0; two && blk < MEMORY_PAGE_BLOCKS; blk++)
        cpu->_memAttr[NABU_RAM_BANK][blk].tCycSync = false;
    for (int i = 0; i < 4; i++)
        msxSeg[i] = (uint8_t)(3 - i);
    memset(msxRtc, 0, sizeof(msxRtc));
    msxRtc[1][10] = msxDisk;                        // 24 hours.
    msxRtcReg = msxRtcMode = 0;

    msxSlots   = 0xC0;
    msxPortC   = 0x50;                              // Tape off, CAPS lamp off.
    msxPsgReg  = 0;
    msxPsg10   = 0;
    sccOn      = false;
    sccPcm     = -1;
    sccGaps    = 0;
    sccTimer(cpu, false);
    sccKey     = sccTest = sccSeen = sccQuiet = 0;
    sccLines   = 0;
    memset(sccWave, 0, sizeof(sccWave));
    memset(sccFreq, 0, sizeof(sccFreq));
    memset(sccVol, 0, sizeof(sccVol));
    memset(sccPos, 0, sizeof(sccPos));
    memset(sccClk, 0, sizeof(sccClk));
    memset(sccWrites, 0, sizeof(sccWrites));
    msxPsgMix  = 0xBF;
    msxPsg15   = 0x8F;
    msxMoonStart(cpu);
    if (msxFmBios && size <= 0x80000)               // Wizard of Wor speaks with MSX-MUSIC, the AY does it better.
    {
        static const uint8_t wow[] = { 'A', 'P', 'R', 'L', 'O', 'P', 'L', 'L', 0xD3, 0x7C, 0xF5, 0x7B, 0xD3, 0x7D, 0x00, 0x00, 0xF1, 0xC9, 0x06, 0x09 };
        const uint8_t *cart = NMSX_CART(cpu);
        for (uint32_t i = 0; i + sizeof(wow) <= size && msxFmBios; i++)
        {
            if (cart[i] == 'A' && memcmp(cart + i, wow, sizeof(wow)) == 0)
            {
                msxFmBios = false;
                debugf("NabuMSX: its FM is speech: no MSX-MUSIC\r\n");
            }
        }
    }
    if (msxFmBios)                                  // MSX-MUSIC's ROM: its name, and of its FM BIOS WRTOPL, the rest RET.
    {
        static const uint8_t wrtopl[] = { 0xD3, 0x7C, 0x7B, 0xD3, 0x7D, 0xC9 };     // A the register, E the value.
        uint8_t *fm = NMSX2_SUB(cpu) + 0x4000;
        memset(fm, 0xC9, 0x4000);
        memcpy(fm + 0x18, "APRLOPLL", 8);
        memcpy(fm + 0x110, wrtopl, sizeof(wrtopl));
        fm[0x122] = 0xAF;                           // TSTBGM: none playing.
    }
    msxJoyNext = 0;
    msxPolled  = 0;
    memset(msxRow, 0xFF, sizeof(msxRow));
    memset(msxJoy, 0xFF, sizeof(msxJoy));
    memset(msxHeldKey, 0xFF, sizeof(msxHeldKey));
    for (int win = 0; win < 8; win++)
        msxMapWin(cpu, win);

    // ROM out and the LEDs off; only the VDP interrupts.
    Z80CPU_writePhysicalIO(cpu, NABU_IO_CONTROL, NABU_CTRL_ROMSEL | NABU_CTRL_VIDEO);
    Z80CPU_writePhysicalIO(cpu, NABU_IO_PSG_ADDR, 7);
    Z80CPU_writePhysicalIO(cpu, NABU_IO_PSG_DATA, 0x7F);
    Z80CPU_writePhysicalIO(cpu, NABU_IO_PSG_ADDR, NABU_PSG_REG_PORTA);
    Z80CPU_writePhysicalIO(cpu, NABU_IO_PSG_DATA, NABU_INT_VDP);
    Z80CPU_writePhysicalIO(cpu, NABU_IO_PSG_ADDR, msxPsgReg);

    for (int port = 0; port < 256; port++)
        msxSavedIo[port] = cpu->_z80PSRAM->ioPtr[port];
    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
        cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc)NabuMSX_IO;
    msxSavedWrite   = cpu->_Z80.write;
    msxSavedNop     = cpu->_Z80.nop;
    msxSavedInta    = cpu->_Z80.inta;
    cpu->_Z80.write = (Z80Write)NabuMSX_writeByte;
    cpu->_Z80.nop   = (Z80Read)NabuMSX_nop;
    cpu->_Z80.inta  = (Z80Read)NabuMSX_inta;
    msxSavedFetch   = cpu->_Z80.fetch_opcode;
    msxSavedRead    = cpu->_Z80.read;
    if (two)
    {
        // The display off, VRAM empty: that is what NabuMsx2_Start takes it for.
        static const uint8_t vdp[4] = { 0x80, 0x81, 0x00, 0x40 };
        (void)NabuPC_VDP(cpu, true, NABU_IO_VDP_CTRL, 0);
        for (int i = 0; i < 4; i++)
            (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, vdp[i]);
        for (int i = 0; i < 0x4000; i++)
            (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, 0);
        (void)NabuPC_VDP(cpu, true, NABU_IO_VDP_CTRL, 0);
        cpu->_Z80.fetch_opcode = (Z80Read)NabuMSX_fetchOpcode;
        if (msxDisk)
            cpu->_Z80.read = (Z80Read)NabuMSX_readByte;
        NabuMsx2_Start(cpu);
    }
    msxOn = true;
    msxFlush();
    debugf("NabuMSX: %s%s %luK, mapper %d, %s\r\n", two ? "MSX2, " : "", msxNextor ? "Nextor" : "cartridge", (unsigned long)(size / 1024),
           (int)msxMapper, ownBios ? "BIOS from file" : "C-BIOS");
}

void NabuMSX_Stop(t_Z80CPU *cpu)
{
    if (!msxOn)
        return;
    msxOn = false;
    NabuMsx2_MenuGone();
    sccTimer(cpu, false);
    if (msxTwo)
    {
        NabuMsx2_Stop(cpu);
        NabuConsole_HideInt(false);
        for (int blk = 0; blk < MEMORY_PAGE_BLOCKS; blk++)
            cpu->_memAttr[NABU_RAM_BANK][blk].tCycSync = msxRamSync;
    }
    cpu->_Z80.fetch_opcode = msxSavedFetch;
    cpu->_Z80.read  = msxSavedRead;
    msxDiskIn = false;
    cpu->_Z80.write = msxSavedWrite;
    cpu->_Z80.nop   = msxSavedNop;
    cpu->_Z80.inta  = msxSavedInta;
    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
        cpu->_z80PSRAM->ioPtr[idx] = msxSavedIo[idx & 0xFF];
    for (int blk = 0; blk < MEMORY_PAGE_BLOCKS; blk++)
        cpu->_membankPtr[blk] = ((uint32_t)MEMBANK_TYPE_RAM << 24) | ((uint32_t)NABU_RAM_BANK << 16) |
                                ((uint32_t)blk * MEMORY_BLOCK_SIZE);
    msxFlush();
}
