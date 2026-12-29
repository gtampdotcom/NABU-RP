/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuPC.h
// Created:         Nov 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     Z80 CPU DRIVER - NABU Personal Computer Persona
//
//                  The NABU PC (1984) is a Z80A-based machine clocked at 3.58MHz (10.738635MHz / 3).
//                  64KB DRAM, 4KB or 8KB IPL ROM overlaid on 0x0000 (control register bit 0),
//                  TMS9918A VDP, AY-3-8910 PSG (its I/O ports carry the interrupt mask/status),
//                  TR1863 HCCA UART to the network adapter (111.86 kbaud), 8251 keyboard UART,
//                  F9318 priority encoder supplying the IM2 vector.
//
//                  I/O map (low 8 bits decoded):
//                    0x00       Control register (W): b0 ROM off, b1 video, b2 printer strobe, b3-5 LEDs.
//                    0x40       PSG data (R/W).
//                    0x41       PSG register latch (W).
//                    0x80       HCCA UART data (R/W).
//                    0x90-0x91  Keyboard 8251 data/status.
//                    0xA0-0xA1  TMS9918A VRAM data / register.
//                    0xB0       Printer data latch (W).
//                    0xC0-0xFF  Option card slots J9-J12 (16 ports each).
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUPC_H
#define NABUPC_H

#include "Z80CPU.h"

// I/O port addresses.
#define NABU_IO_CONTROL         0x00    // Control register (W).
#define NABU_IO_PSG_DATA        0x40    // AY-3-8910 data (R/W).
#define NABU_IO_PSG_ADDR        0x41    // AY-3-8910 register latch (W).
#define NABU_IO_HCCA            0x80    // HCCA UART data (R/W).
#define NABU_IO_KBD_DATA        0x90    // Keyboard 8251 data.
#define NABU_IO_KBD_CTRL        0x91    // Keyboard 8251 status/command.
#define NABU_IO_VDP_DATA        0xA0    // TMS9918A VRAM data (R/W).
#define NABU_IO_VDP_CTRL        0xA1    // TMS9918A register/status (R/W).
#define NABU_IO_PRINTER         0xB0    // Printer data latch (W).

// Control register bits.
#define NABU_CTRL_ROMSEL        0x01    // 1 = IPL ROM switched out, RAM visible at 0x0000.
#define NABU_CTRL_VIDEO         0x02    // Video mode select.
#define NABU_CTRL_STROBE        0x04    // Printer strobe.
#define NABU_CTRL_LED_MASK      0x38    // Front panel LEDs (alert, pause, interrupt).

// PSG registers carrying the interrupt logic.
#define NABU_PSG_REG_PORTA      14      // Port A (output): interrupt mask, b7 HCCA RX ... b0 J12.
#define NABU_PSG_REG_PORTB      15      // Port B (input): b0 /INT pending, b1-3 encoder vector, b4 printer
                                        // busy, b5 HCCA framing error, b6 HCCA overrun.

// Interrupt mask bits (PSG port A) and the IM2 vector the F9318 presents for each source.
#define NABU_INT_HCCA_RX        0x80
#define NABU_INT_HCCA_TX        0x40
#define NABU_INT_KEYBOARD       0x20
#define NABU_INT_VDP            0x10
#define NABU_VEC_HCCA_RX        0x00
#define NABU_VEC_HCCA_TX        0x02
#define NABU_VEC_KEYBOARD       0x04
#define NABU_VEC_VDP            0x06

// Memory layout.
#define NABU_ROM_MAX_SIZE       0x2000  // 8KB IPL (Rev B / Ver 29); the original Rev A IPL is 4KB.
#define NABU_ROM_MIN_SIZE       0x1000

// Boot segment: loaded here by the IPL, which then marks the end of RAM and jumps to its third byte.
#define NABU_LOAD_ADDR          0x140D
#define NABU_LOAD_MAX           (0xFFFE - NABU_LOAD_ADDR)

#define NABU_RAM_BANK           0       // PSRAM bank for the 64KB Z80 RAM.
#define NABU_ROM_BANK           1       // PSRAM bank for the IPL ROM image.
#define NABU_HCCA_BANK          2       // PSRAM banks 2-3: virtual network adapter segment buffer.
#define NABU_MENU_BANK          4       // Boot menu ROM, and NabuDisk's state that stays over a reset (banks 5-9:
                                        // free but for programs, NabuNative.h, and a screenshot).
#define NABU_MENU_DIR_BANK      10      // Banks 10-22: the boot menu's folder, read again after a program, whose they are.
#define NABU_MENU_DIR_BANKS     13
#define NABU_MENU_IPL_BANK      23      // IPL ROM booted from the menu.
#define NABU_MSX_BIOS_BANK      24      // MSX: BIOS.
#define NABU_MSX_CART_BANK      25      // Banks 25-32: MSX cartridge, any ROM read from the SD card.
#define NABU_MSX_CART_BANKS     8
#define NABU_CON_CART_BANKS     16      // Banks 25-40: the biggest console cartridge.
#define NABU_MSX2_CART_BANKS    64      // Banks 25-88: an MSX2 cartridge, 4M as ASCII16 reaches (the 8K mappers 2M).
#define NABU_MSX2_FOLDER_BANK   41      // Banks 41-56: with a disk, the folder that is its second (NabuMsx2Fold.inl).
#define NABU_MSX2_SUB_BANK      89      // MSX2: sub ROM.
#define NABU_MSX2_RAM_BANK      90      // Banks 90-92: the RAM mapper's 12 pages after the first 4.
#define NABU_MSX2_MORE_BANK     26      // Banks 26-37: 48 more if it has a disk and no cartridge,
#define NABU_MSX2_DISK_BANK     38      // banks 38-39: the disk's.
#define NABU_MSX2_NEXTOR_BANK   40      // With a disk: Nextor's ROM, its second 64K (the first in bank 25).

// Host clock cycles to hold off after a VDP access (TMS9918A needs ~2-8us between CPU accesses,
// the real Z80's instruction fetch cycles provide that gap naturally).
#define NABU_VDP_WAIT_CYCLES    12

// Function pointer types for interface dispatch (same pattern as Sharp MZ / Einstein).
typedef uint8_t (*t_NabuInitFunc)(t_Z80CPU *cpu, t_drvIFConfig *config);
typedef uint8_t (*t_NabuResetFunc)(t_Z80CPU *cpu);
typedef uint8_t (*t_NabuPollFunc)(t_Z80CPU *cpu);
typedef uint8_t (*t_NabuTaskFunc)(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);

typedef struct
{
    const char              *interfaceFuncName;
    bool                    active;
    t_NabuInitFunc          initFuncPtr;
    t_NabuResetFunc         resetFuncPtr;
    t_NabuPollFunc          pollFuncPtr;
    t_NabuTaskFunc          taskFuncPtr;
} t_NabuInterfaceFuncMap;

// Public API.
uint8_t NabuPC_Init(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig,
                    t_drvConfig *config, const char *ifName);

// Hand the memory map to an interface: the IPL overlay stops switching memory. False if the driver
// runs in physical mode and has no map to give.
bool NabuPC_TakeMemory(t_Z80CPU *cpu);

// All memory physical (a card with its own, as the RomWBW card in whose socket the picoZ80 is), until the next
// reset gives the map back; the block of keep, where the caller runs, at the card's first MMU write (78h-7Ch).
// False in physical mode, or if an interface has the map.
bool NabuPC_BootPhysical(t_Z80CPU *cpu, uint16_t keep);

// A VDP access, NABU_IO_VDP_x, with the time the VDP needs.
// The NABU's Z80 at 3.58 MHz (NabuPace.h), or as fast as it goes: the menu, the consoles and the MSX (own timing).
void NabuPC_RealSpeed(bool on);
// The NABU's own RAM, refreshed, instead of ours until a reset; keep: in this block only from the ROM's first write to
// the control register (the code that asks is there). False if the memory is not ours to give.
bool NabuPC_RealRam(t_Z80CPU *cpu, uint16_t keep, bool check);      // check: what is wrong with it, to the log.
uint8_t NabuPC_VDP(t_Z80CPU *cpu, bool read, uint16_t port, uint8_t data);
uint8_t NabuPC_VDPFast(t_Z80CPU *cpu, bool read, uint16_t port, uint8_t data);

// What a VDP register was last set to, 0-7.
uint8_t NabuPC_VDPReg(int reg);
void NabuPC_VDPState(uint16_t *addr, bool *read, bool *second, uint8_t *first);  // VRAM's address and the control port's.

// True if the driver's own ROM overlay is in use: virtual mode, memory not taken by an interface.
bool NabuPC_OwnsRom(void);

// Put another ROM image into the overlay. Size 0 = the IPL in NABU_ROM_BANK, at its own size. The code
// calling for it must run from RAM above NABU_ROM_MAX_SIZE.
void NabuPC_SetRom(t_Z80CPU *cpu, uint8_t bank, uint16_t size);

// Copies the motherboard's ROM again (it is the one of size 0 above). name: "14p", "Rev A" ..., or "?" and its checksum.
// False: it could not be read, and what was there stays. As above for the code that calls, not from another core.
bool NabuPC_ReadRom(t_Z80CPU *cpu, char *name, size_t len);

#endif  // NABUPC_H
