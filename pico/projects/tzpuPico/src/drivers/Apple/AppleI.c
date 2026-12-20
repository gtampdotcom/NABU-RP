/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            AppleI.c
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     6502 CPU DRIVER - Apple I (Apple-1) persona.
//
//                  The Apple I is a 6502, RAM, a 256-byte monitor ROM and one 6820/6821 PIA whose two
//                  ports are an ASCII keyboard and a character-only video terminal. There is no video
//                  memory, no interrupt source and no DMA, so the CPU is the sole master of its RAM -
//                  which is what lets the bus engine shadow it completely.
//
//                  Memory map (the original board, and the replica boards - Replica 1, PE6502 and the
//                  like - which are what most people run today):
//
//                      $0000-$7FFF   RAM          4K or 8K on an original, 32K on the replicas
//                      $C000-$C1FF   ACI          the cassette interface card (when fitted)
//                      $D010-$D013   PIA          partially decoded: any $Dxxx address with A4 set
//                      $E000-$EFFF   BASIC        Integer BASIC (RAM on an original, ROM on replicas)
//                      $FF00-$FFFF   Woz monitor  256 bytes
//
//                  The PIA registers, in the names the Woz monitor uses (RS1/RS0 = A1/A0):
//
//                      $D010 KBD    port A data: the key, bit 7 set; reading it clears the strobe flag
//                      $D011 KBDCR  control A: bit 7 = a key is waiting (CA1 strobe seen)
//                      $D012 DSP    port B data: write = character to the display (PB0-6);
//                                   read bit 7 (PB7) = the display is still busy with the last one
//                      $D013 DSPCR  control B
//
//                  What the driver does:
//                    - MACHINE TUNING: declares the map to the bus engine - the I/O window $C000-$DFFF
//                      (ACI + PIA: never speculated into) and the CPU-owned RAM $0000-$7FFF (shadowed,
//                      reads served from the shadow). Every value is a default the config overrides;
//                      a 4K original sets shadowwrhi to 0x1000.
//                    - ROMS: driver-level ROM images (Woz monitor, Integer BASIC, Krusader, the ACI
//                      firmware ...) load into the address space as virtual ROM, exactly as the Open6502
//                      persona does - the same loader, the same JSON shape.
//                    - TERMINAL ("terminal"):
//                        physical  the machine's own keyboard and display (default; nothing virtual).
//                        virtual   a virtual PIA answers $Dxxx (A4 set): keys come from, and the display
//                                  goes to, a USB serial port. For a bare board with no keyboard or video.
//                        mirror    the real PIA keeps running the real keyboard and display; the USB
//                                  serial port is joined to both - typed characters are served ahead of
//                                  the physical keyboard, displayed characters go to both, and the real
//                                  display's busy line still paces the output. Ideal for pasting programs.
//                      "usb" picks the USB serial port (2-4, default 2 = port A).
//
//                  Terminal translation, both directions, is the Apple I's own: the display shows
//                  upper case, CR is a newline and other control codes are ignored; keys are folded to
//                  upper case (the Woz monitor's hex parser expects it), LF and CR+LF become one CR,
//                  and Backspace/Delete become '_', the Apple I's rubout.
//
//                    - CASSETTE: the "if" entry CMT-ACI puts a virtual ACI card at $C000-$C0FF
//                      (AppleACI.c): WAV/BIN tape images from the SD card, recordings saved back. Without
//                      it a physical ACI card works as-is - the I/O window passes it through untouched.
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

// NB: #included insitu by M6502CPU.c (the house driver pattern), after Open6502.c whose ROM loader
// it shares. The includes below are for the parts of the TU it adds to.
#include <tusb.h>
#include "usb_bridge.h"
#include "drivers/ByteRing.h"
#include "drivers/Apple/AppleI.h"

#define A1_PIA_LO        0xD000          // The PIA's decode: all of $Dxxx...
#define A1_PIA_HI        0xE000
#define A1_PIA_A4        0x0010          // ...with A4 set. A4 clear is not the PIA (the bus as it is).

#define A1_PIA_KBD       0               // RS1/RS0.
#define A1_PIA_KBDCR     1
#define A1_PIA_DSP       2
#define A1_PIA_DSPCR     3

#define A1_CR_DATA       0x04            // Control register bit 2: 1 = data register, 0 = DDR.
#define A1_CR_IRQ1       0x80            // Control register bit 7: CA1/CB1 transition seen (read only).
#define A1_CR_WMASK      0x3F            // Bits the CPU can write.

static struct
{
    // Configuration (config parse -> Init).
    uint8_t    termMode;
    int8_t     usbItf;
    // Virtual PIA state (Core 1).
    uint8_t    cra, crb, ddra, ddrb, ora, orb;
    uint8_t    lastKey;                  // Port A input as last presented (the PA lines hold the key).
    // Terminal bridge. kbd: Core 0 (USB) -> Core 1 (KBD read). dsp: Core 1 (DSP write) -> Core 0 (USB).
    t_byteRing kbd;
    t_byteRing dsp;
    uint8_t    lastInCr;                 // Core 0: the previous input byte was CR (folds CR+LF).
    volatile uint8_t inPump;             // Re-entry guard for the chained USB pump.
    void     (*prevPump)(int cdcItf);
    void     (*prevReset)(t_M6502CPU *cpu);
    // Statistics.
    volatile uint32_t keys, chars, drops;
} s_a1 = { .termMode = APPLEI_TERM_PHYSICAL, .usbItf = APPLEI_USB_DEFAULT };

void AppleI_SetTerminal(uint8_t mode)
{
    s_a1.termMode = (mode <= APPLEI_TERM_MIRROR) ? mode : APPLEI_TERM_PHYSICAL;
}

void AppleI_SetUsb(int itf)
{
    // Only ports 2-4 are bridged by the Core 0 USB loop (0 is the console, 1 the debug shell).
    if (itf >= 2 && itf < CFG_TUD_CDC)
        s_a1.usbItf = (int8_t) itf;
    else
    {
        debugf("AppleI: usb %d is not a bridged serial port (2-%d), using %d\n", itf, CFG_TUD_CDC - 1, APPLEI_USB_DEFAULT);
        s_a1.usbItf = APPLEI_USB_DEFAULT;
    }
}

void AppleI_Stats(uint32_t *keys, uint32_t *chars, uint32_t *drops)
{
    if (keys)  *keys  = s_a1.keys;
    if (chars) *chars = s_a1.chars;
    if (drops) *drops = s_a1.drops;
}

//---------------------------------------------------------------------------------------------------
// Machine tuning - the Apple I map for the bus engine (see the header comment).
//---------------------------------------------------------------------------------------------------
void AppleI_Tuning(t_M6502CPU *cpu)
{
    (void) cpu;

    g_ioRegionLo   = 0xC000;   // ACI $C000-$C1FF + PIA $D000-$DFFF: never speculated into or across.
    g_ioRegionHi   = 0xE000;
    g_shadowWrLo   = 0x0000;   // RAM: the CPU is its only master (no video memory, no DMA).
    g_shadowWrHi   = 0x8000;   // 32K as the replica boards fit; a 4K original overrides with 0x1000.
    g_pageRegAddr  = 0x0000;   // No paging hardware.
    g_pageRegMask  = 0x0000;
    g_pageRegionLo = 0x0000;
    g_pageRegionHi = 0x0000;
}

//---------------------------------------------------------------------------------------------------
// Virtual PIA. Runs on Core 1 inside m6502_run: RAM-resident, no printing, no flash.
//---------------------------------------------------------------------------------------------------
static void __not_in_flash_func(a1PiaReset)(void)
{
    s_a1.cra = s_a1.crb = 0;
    s_a1.ddra = s_a1.ddrb = 0;
    s_a1.ora = s_a1.orb = 0;
}

static uint8_t *__not_in_flash_func(a1PiaFunc)(t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    bool mirror = (s_a1.termMode == APPLEI_TERM_MIRROR);

    // A4 clear: not the PIA on the Apple I's decode - the bus exactly as it is.
    if ((addr & A1_PIA_A4) == 0)
    {
        if (read)
            return ((uint8_t *) (uintptr_t) M6502CPU_readPhysicalMem(cpu, addr));
        M6502CPU_writePhysicalMem(cpu, addr, data);
        return (NULL);
    }

    uint8_t reg = (uint8_t) (addr & 3);

    if (read)
    {
        bool    keyWaiting = !byteRingEmpty(&s_a1.kbd);
        uint8_t v;

        switch (reg)
        {
            case A1_PIA_KBD:
                if (s_a1.cra & A1_CR_DATA)
                {
                    if (keyWaiting)
                    {
                        // A USB key is served first; in mirror mode the real PIA is not read, so a
                        // physical key that arrived meanwhile keeps its strobe and is read next.
                        uint8_t k;
                        byteRingPop(&s_a1.kbd, &k);
                        s_a1.lastKey = (uint8_t) (k | 0x80);
                        s_a1.cra    &= (uint8_t) ~A1_CR_IRQ1;
                        s_a1.keys++;
                        v = s_a1.lastKey;
                    }
                    else if (mirror)
                        v = M6502CPU_readPhysicalMem(cpu, addr);
                    else
                    {
                        s_a1.cra &= (uint8_t) ~A1_CR_IRQ1;
                        v = s_a1.lastKey;      // The PA lines still hold the last key; bit 7 is wired high.
                    }
                }
                else
                    v = mirror ? M6502CPU_readPhysicalMem(cpu, addr) : s_a1.ddra;
                break;

            case A1_PIA_KBDCR:
                v = mirror ? M6502CPU_readPhysicalMem(cpu, addr) : (uint8_t) (s_a1.cra & A1_CR_WMASK);
                if (keyWaiting)
                    v |= A1_CR_IRQ1;
                break;

            case A1_PIA_DSP:
                if (s_a1.crb & A1_CR_DATA)
                {
                    // PB7 = display busy. Virtually: busy only while the USB side is backed up (that is
                    // the terminal's flow control). Mirrored: the real display's busy as well.
                    uint8_t busy = byteRingHasSpace(&s_a1.dsp) ? 0x00 : 0x80;
                    v = mirror ? (uint8_t) (M6502CPU_readPhysicalMem(cpu, addr) | busy)
                               : (uint8_t) ((s_a1.orb & 0x7F) | busy);
                }
                else
                    v = mirror ? M6502CPU_readPhysicalMem(cpu, addr) : s_a1.ddrb;
                break;

            default:   // A1_PIA_DSPCR
                v = mirror ? M6502CPU_readPhysicalMem(cpu, addr) : (uint8_t) (s_a1.crb & A1_CR_WMASK);
                break;
        }
        return ((uint8_t *) (uintptr_t) v);
    }

    // Writes: the virtual PIA tracks every register (it must know which register RS selects), and in
    // mirror mode the real PIA receives the write as well, so the real keyboard and display stay live.
    if (mirror)
        M6502CPU_writePhysicalMem(cpu, addr, data);

    switch (reg)
    {
        case A1_PIA_KBD:
            if (s_a1.cra & A1_CR_DATA)
                s_a1.ora = data;
            else
                s_a1.ddra = data;
            break;

        case A1_PIA_KBDCR:
            s_a1.cra = (uint8_t) ((s_a1.cra & A1_CR_IRQ1) | (data & A1_CR_WMASK));
            break;

        case A1_PIA_DSP:
            if (s_a1.crb & A1_CR_DATA)
            {
                s_a1.orb = data;
                if (!byteRingPush(&s_a1.dsp, (uint8_t) (data & 0x7F)))
                    s_a1.drops++;        // Only possible if the CPU ignored PB7 (busy).
                else
                    s_a1.chars++;
            }
            else
                s_a1.ddrb = data;
            break;

        default:   // A1_PIA_DSPCR
            s_a1.crb = (uint8_t) ((s_a1.crb & A1_CR_IRQ1) | (data & A1_CR_WMASK));
            break;
    }
    return (NULL);
}

// Host /RESET resets the real PIA, so it resets the virtual one too (the Woz monitor's first act after
// reset is a DDRB write, which only lands if CRB bit 2 is clear), and stops the virtual cassette.
static void a1HostReset(t_M6502CPU *cpu)
{
    a1PiaReset();
    if (AppleACI_Enabled())
        AppleACI_Reset();
    if (s_a1.prevReset)
        s_a1.prevReset(cpu);
}

// Turn every A4-set address of $Dxxx into a FUNC entry. The 512-byte blocks the PIA lives in become
// per-address so that A4-clear addresses keep the block's own (physical) mapping.
static void a1InstallPia(t_M6502CPU *cpu)
{
    for (uint32_t blk = A1_PIA_LO / MEMORY_BLOCK_SIZE; blk < A1_PIA_HI / MEMORY_BLOCK_SIZE; blk++)
    {
        uint32_t ent  = cpu->_SRAM.membankPtr[blk];
        uint32_t base = blk * MEMORY_BLOCK_SIZE;

        if ((ent >> 24) != MEMBANK_TYPE_PTR)
        {
            for (uint32_t a = base; a < base + MEMORY_BLOCK_SIZE; a++)
                cpu->_PSRAM->memPtr[a] = ent;
            cpu->_SRAM.membankPtr[blk] = (MEMBANK_TYPE_PTR << 24) | base;
        }
    }
    for (uint32_t a = A1_PIA_LO; a < A1_PIA_HI; a++)
    {
        cpu->_PSRAM->memPtr[a]   = (MEMBANK_TYPE_FUNC << 24) | a;
        M6502_SET_MEMIO(cpu, a, a1PiaFunc);
    }
    g_qBufLen = 0;                       // Stream barrier: the region's meaning just changed.
}

//---------------------------------------------------------------------------------------------------
// USB serial bridge. Core 0, from pollUSBtoUART: TinyUSB is only safe there. Chained in front of any
// other user of the hook (the device framework chains itself in front of this one in turn).
//---------------------------------------------------------------------------------------------------
static void a1UsbPump(int cdcItf)
{
    uint8_t b;
    int     budget = 64;

    if (cdcItf != s_a1.usbItf || s_a1.termMode == APPLEI_TERM_PHYSICAL)
    {
        // Not ours. The guard stops a chain loop should a config re-apply ever re-link the hook.
        if (s_a1.prevPump && !s_a1.inPump)
        {
            s_a1.inPump = 1;
            s_a1.prevPump(cdcItf);
            s_a1.inPump = 0;
        }
        return;
    }

    // Keyboard: USB -> virtual PIA, translated to what an Apple I keyboard sends.
    while (budget-- > 0 && byteRingHasSpace(&s_a1.kbd) && tud_cdc_n_available(cdcItf))
    {
        if (tud_cdc_n_read(cdcItf, &b, 1) != 1)
            break;
        b &= 0x7F;
        if (b == '\n')
        {
            if (s_a1.lastInCr)
            {
                s_a1.lastInCr = 0;       // CR+LF: the LF is the second half of one Return.
                continue;
            }
            b = '\r';
        }
        s_a1.lastInCr = (b == '\r');
        if (b >= 'a' && b <= 'z')
            b = (uint8_t) (b - 'a' + 'A');
        else if (b == 0x08 || b == 0x7F)
            b = '_';                     // The Apple I's rubout.
        byteRingPush(&s_a1.kbd, b);
    }

    // Display: virtual PIA -> USB. With no terminal attached the characters are discarded - as a real
    // display would show them to nobody - rather than backing up and stalling the machine on PB7.
    bool connected = tud_cdc_n_connected(cdcItf);
    while (byteRingPop(&s_a1.dsp, &b))
    {
        if (!connected)
            continue;
        if (b == '\r')
        {
            if (tud_cdc_n_write_available(cdcItf) < 2)
            {
                // No room for the newline pair: put it back for the next poll (the ring is single
                // consumer, so stepping the tail back is safe here).
                s_a1.dsp.tail = (uint16_t) ((s_a1.dsp.tail - 1) & BYTERING_MASK);
                break;
            }
            tud_cdc_n_write(cdcItf, "\r\n", 2);
        }
        else if (b >= 0x20 && b < 0x7F)
        {
            if (tud_cdc_n_write_available(cdcItf) < 1)
            {
                s_a1.dsp.tail = (uint16_t) ((s_a1.dsp.tail - 1) & BYTERING_MASK);
                break;
            }
            tud_cdc_n_write(cdcItf, &b, 1);
        }
        // Other control codes: the Apple I display ignores them.
    }
    if (connected)
        tud_cdc_n_write_flush(cdcItf);
}

//---------------------------------------------------------------------------------------------------
// Persona entry point. Called once by M6502CPU_InitDrivers with the driver's ROM configuration.
//---------------------------------------------------------------------------------------------------
uint8_t *AppleI_Init(t_M6502CPU *cpu, t_drvROMConfig *config)
{
    static const char *termName[] = { "physical", "virtual", "mirror" };

    debugf("AppleI: Apple I persona\n");

    if (cpu == NULL)
        return (NULL);

    // Driver-level ROM images (Woz monitor, BASIC, ...): the shared Open6502 loader.
    int romCount = 0;
    for (int d = 0; d < cpu->_drivers.drvCount; d++)
    {
        if (cpu->_drivers.driver[d].romConfig == config)
        {
            romCount = cpu->_drivers.driver[d].romCount;
            break;
        }
    }
    for (int r = 0; config != NULL && r < romCount; r++)
        Open6502_loadROM(cpu, &config[r]);

    a1PiaReset();
    byteRingReset(&s_a1.kbd);
    byteRingReset(&s_a1.dsp);
    s_a1.lastKey  = 0x80;
    s_a1.lastInCr = 0;

    // Virtual cassette interface (after the ROMs: its PROM is whatever $C100-$C1FF holds).
    if (AppleACI_Enabled())
    {
        AppleACI_Init(cpu);
        for (int d = 0; d < cpu->_drivers.drvCount; d++)
        {
            if (cpu->_drivers.driver[d].romConfig == config)
            {
                cpu->_drivers.driver[d].pollPtr = (t_PollFunc) AppleACI_Poll;
                break;
            }
        }
    }

    // Host reset hook: the virtual PIA and the virtual cassette both follow /RESET. Never chain to
    // ourselves: the simulator re-applies a config with statics retained.
    if ((s_a1.termMode != APPLEI_TERM_PHYSICAL || AppleACI_Enabled()) && g_hostResetHook != a1HostReset)
    {
        s_a1.prevReset  = g_hostResetHook;
        g_hostResetHook = a1HostReset;
    }

    if (s_a1.termMode == APPLEI_TERM_PHYSICAL)
    {
        debugf("AppleI: terminal = physical (the machine's own keyboard and display)\n");
        return (NULL);
    }

    a1InstallPia(cpu);

    if (g_usbSerialPump != a1UsbPump)
    {
        s_a1.prevPump  = g_usbSerialPump;
        g_usbSerialPump = a1UsbPump;
    }

    debugf("AppleI: terminal = %s - virtual PIA at $D010-$D013 (A4-decoded through $Dxxx), USB serial port %d%s\n",
           termName[s_a1.termMode], s_a1.usbItf,
           s_a1.termMode == APPLEI_TERM_MIRROR ? " joined to the real keyboard and display" : "");
    return (NULL);
}
