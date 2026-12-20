/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            devices.c
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     Virtual device framework and signal interlink.
//                  Parses the "device" and "interlink" arrays of a z80 configuration, instantiates the
//                  chips, installs their address decodes into the IO/memory dispatch tables, builds the
//                  signal netlist and settles it.
//
//                  See devices.h and docs/VIRTUAL_Z80DMA_DESIGN.md sections 3 and 5.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Aug 2026 v1.0 - Initial write.
//
// Notes:           See Makefile to enable/disable conditional components
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////
// This source file is free software: you can redistribute it and/or modify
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

#include <string.h>
#include <stdlib.h>
#include <pico/stdlib.h>
#include <unistd.h>
#ifdef TARGET_CPU_M6502
#include "M6502CPU.h"
#include "drivers/Acorn/BBCNet.h"   // Econet/AUN engine behind the MC6854 catalogue device.
#include "drivers/Acorn/BBCFDC.h"   // floppy controller engine behind the WD1770 / I8271 catalogue devices.
#elif defined(TARGET_CPU_M6809)
#include "M6809CPU.h"
#else
#include "Z80CPU.h"
#endif
#include "devices.h"
#include "debug.h"
#include "drivers/Z80DMA.h"
#include "drivers/Z80CTC.h"
#include "drivers/Z80PIO.h"
#include "drivers/PIT8253.h"
#include "drivers/PPI8255.h"
// Every device is available to every model - the intended home is the OpenZ80 and BaseZ80 builds, but
// a Sharp/Amstrad/Tatung persona can use them too, so the chip models live in the common source set.
#ifdef TARGET_CPU_Z80
#include "drivers/Sharp/MZ.h"
#include "drivers/Sharp/WD1773.h"
#endif
#include "drivers/MC6850.h"
#include "drivers/I8251.h"
#include "drivers/MSM5832.h"
#include "drivers/Centronics.h"
#include "drivers/Z80SIO.h"
#include "usb_bridge.h"
#include "ESP.h"
#include <time.h>
#include <tusb.h>
#include "hardware/timer.h"

// ---------------------------------------------------------------------------------------------------
// Signal table.  One entry per declared pin of every instance, plus the cpu.* pseudo device.
// Levels are ELECTRICAL: 1 = high.
// ---------------------------------------------------------------------------------------------------
typedef struct
{
    int8_t   devIdx;           // Index into g_dev, or -1 for the cpu.* pseudo device.
    uint8_t  pinIdx;           // Index into that device type's signal declaration table.
    uint8_t  dir;              // Declared direction.
    bool     isOutputNow;      // Runtime direction for SIG_BIDIR pins.
    bool     level;            // Current level.
    bool     openDrain;
    const t_devSignalDecl *decl;
} t_signal;

// One interlink node: a destination input driven by an expression over source terms.
typedef struct
{
    int16_t  dst;                          // Destination signal handle.
    uint8_t  op;                           // IL_*.
    uint8_t  srcCount;
    int16_t  src[INTERLINK_MAX_SRC];       // Source handles, or -1 for a constant.
    bool     srcInvert[INTERLINK_MAX_SRC];
    bool     srcConst[INTERLINK_MAX_SRC];  // Term is a literal.
    bool     srcConstVal[INTERLINK_MAX_SRC];
    bool     enable;
} t_ilNode;

// Signal owners that are not catalogue device instances.  A driver or interface card (X1FDC, MZ8BFI, ...)
// has real wires too - an FDC's DRQ and INTRQ are exactly the sort of thing another chip wants to see - but
// it is not instantiated from the device list and so has no t_devInstance to hang pins off.  Registering an
// owner here gives it entries in the same signal table, so its pins can be named in an interlink like any
// other: "src":["x1fdc.DRQ"], "dst":"fddma.RDY".
//
// Encoded in t_signal.devIdx: >= 0 is a device instance, -1 is the cpu.* pseudo device, and <= -2 is
// (-devIdx - 2) into this table.
typedef struct
{
    char             id[DEVICE_ID_LEN];
    t_sigOwnerFunc   signalFuncPtr;        // Called when one of its INPUT pins is driven (may be NULL).
    void            *ctx;
} t_sigOwner;

static t_sigOwner     g_sigOwner[SIGNAL_OWNER_MAX];
static int            g_sigOwnerCount = 0;

static t_devInstance  g_dev[DEVICE_MAX];
static int            g_devCount = 0;
static t_signal       g_sig[DEVICE_SIGNALS_MAX];
static int            g_sigCount = 0;
static t_ilNode       g_node[INTERLINK_MAX_NODES];
static int            g_nodeCount = 0;

// Reverse index: for each signal, the nodes which reference it as a source.  Built once at config time
// so driving a pin costs O(fan-out) rather than O(all nodes).
static uint8_t        g_fanout[DEVICE_SIGNALS_MAX][8];
static uint8_t        g_fanoutCount[DEVICE_SIGNALS_MAX];

static t_CPU      *g_cpu = NULL;
static bool           g_settleWarned = false;

// Interrupt daisy chain: devices in priority order, highest first.
#ifdef TARGET_CPU_Z80
static int            g_daisy[DEVICE_MAX];  // Z80 only: the IM2 daisy chain (a 6502 has no vectored interrupts).
#endif
static int            g_daisyCount = 0;

#ifdef TARGET_CPU_Z80
// Any interrupt hooks that were already installed (e.g. by an RS-232C card's SIO) are chained to,
// never overwritten - that card is simply another device on the chain.
static uint8_t      (*g_prevIntAck)(t_CPU *cpu) = NULL;
static void         (*g_prevIntReti)(t_CPU *cpu) = NULL;

// Forward declarations - the device bindings below keep the chain up to date as their interrupts
// come and go, and the configuration pass installs the acknowledge/RETI hooks.
static void    devicesUpdateDaisy(void);
static void    devicesBuildDaisy(void);
static uint8_t devicesIntAckHook(t_CPU *cpu);
static void    devicesIntRetiHook(t_CPU *cpu);

// Per-instance chip state.  Static so there is no allocation and no PSRAM indirection on any hot path.
static t_Z80DMA       g_dmaState[DEVICE_MAX];
static int            g_dmaStateUsed = 0;
#else
// 6502: interrupts are a level (IRQ) or an edge (NMI) with no acknowledge cycle, so there is no daisy
// chain to build and nothing to hook in the core; cpu.IRQ drives g_m6502DevIrq, which the core ORs with
// the physical /IRQ sample on every instruction (see M6502CPU.h).
static void    devicesUpdateDaisy(void) {}
static void    devicesBuildDaisy(void)  {}
#endif
static t_Z80CTC       g_ctcState[DEVICE_MAX];
static int            g_ctcStateUsed = 0;
static t_Z80PIO       g_pioState[DEVICE_MAX];
static int            g_pioStateUsed = 0;
static t_PIT8253      g_pitState[DEVICE_MAX];
static int            g_pitStateUsed = 0;
static t_PPI8255      g_ppiState[DEVICE_MAX];
static int            g_ppiStateUsed = 0;

#ifdef TARGET_CPU_Z80
// The floppy controller needs a per-drive image buffer big enough for an Extended DSK, so there is only
// ever one instance and its buffers come from the heap.
#define FDC_MAX_DRIVES      4
static t_WD1773       g_fdcState;
static bool           g_fdcUsed = false;
static uint8_t       *g_fdcBuf = NULL;
static uint32_t       g_fdcBufPerDrive = 0;
static int            g_fdcDrives = 0;
static char          *g_fdcName[FDC_MAX_DRIVES];
static int            g_fdcCurDrive = 0;
#endif

static t_MC6850       g_aciaState[DEVICE_SERIAL_MAX];
static int            g_aciaStateUsed = 0;
static t_I8251        g_usartState[DEVICE_SERIAL_MAX];
static int            g_usartStateUsed = 0;
static t_MSM5832      g_rtcState[DEVICE_MAX];
static int            g_rtcStateUsed = 0;
static t_Centronics   g_prnState[DEVICE_PRN_MAX];
static int            g_prnStateUsed = 0;
static t_Z80SIO       g_dartState[DEVICE_SERIAL_MAX];
static int            g_dartStateUsed = 0;

// Interrupt line levels for the serial parts, written by the chip models and read by the wrappers.
static volatile bool  g_serialInt[DEVICE_MAX];
static int            g_serialIntUsed = 0;

// CDC channel ownership, so the Core 0 USB pump can find the device which owns an interface.
static int8_t         g_cdcOwner[CFG_TUD_CDC];  // Device index per CDC interface, -1 = unowned.
static void         (*g_prevUsbPump)(int cdcItf) = NULL;

// Devices which need free-running work, serviced from the Core 0 alarm.
static int            g_tickDev[DEVICE_MAX];
static int            g_tickCount = 0;
static volatile bool  g_tickRunning = false;
static uint64_t       g_tickLastUs = 0;
static uint32_t       g_hostClkHz = 3540000;   // Overwritten from the measured host clock at config.

// ---------------------------------------------------------------------------------------------------
// cpu.* pseudo device.  Lets a wire reach the machine itself.
// ---------------------------------------------------------------------------------------------------
#ifdef TARGET_CPU_M6502
// The 6502 has no bus-request handshake, no I/O space and no interrupt acknowledge cycle. Its two
// interrupt inputs are what a board wires peripherals to: /IRQ is a level (wire-AND of open-drain
// outputs), /NMI is an edge. RDY and SO exist on the pins but nothing virtual drives them yet.
enum { CPUPIN_IRQ = 0, CPUPIN_NMI, CPUPIN_RESET, CPUPIN_RDY, CPUPIN_SO, CPUPIN_SYNC, CPUPIN_CLK, CPUPIN_COUNT };

static const t_devSignalDecl cpuSignals[] = {
    { "IRQ",    "Maskable interrupt request (level, open drain)",   SIG_IN,  true,  1, true  },
    { "NMI",    "Non maskable interrupt (falling edge)",            SIG_IN,  true,  1, true  },
    { "RESET",  "Reset",                                            SIG_IN,  true,  1, false },
    { "RDY",    "Ready (hold the CPU)",                             SIG_IN,  false, 1, false },
    { "SO",     "Set overflow flag",                                SIG_IN,  true,  1, false },
    { "SYNC",   "Opcode fetch",                                     SIG_OUT, false, 0, false },
    { "CLK",    "System clock (PHI2)",                              SIG_OUT, false, 0, false },
};
#elif defined(TARGET_CPU_M6809)
// The 6809's interrupt inputs: /IRQ and /FIRQ are levels, /NMI is taken on its falling edge (the core
// does the edge detection from the level it is given), /HALT is a level that stops the CPU at the
// next instruction boundary and floats the bus. All of them are ORed into the core's live line sample.
enum { CPUPIN_IRQ = 0, CPUPIN_FIRQ, CPUPIN_NMI, CPUPIN_HALT, CPUPIN_RESET, CPUPIN_BA, CPUPIN_BS, CPUPIN_CLK, CPUPIN_COUNT };

static const t_devSignalDecl cpuSignals[] = {
    { "IRQ",    "Maskable interrupt request (level, open drain)",   SIG_IN,  true,  1, true  },
    { "FIRQ",   "Fast interrupt request (level, open drain)",       SIG_IN,  true,  1, true  },
    { "NMI",    "Non maskable interrupt (falling edge)",            SIG_IN,  true,  1, true  },
    { "HALT",   "Halt at the next instruction (level)",             SIG_IN,  true,  1, false },
    { "RESET",  "Reset",                                            SIG_IN,  true,  1, false },
    { "BA",     "Bus available",                                    SIG_OUT, false, 0, false },
    { "BS",     "Bus status",                                       SIG_OUT, false, 0, false },
    { "CLK",    "System clock (E)",                                 SIG_OUT, false, 0, false },
};
#else
enum { CPUPIN_BUSACK = 0, CPUPIN_BUSRQ, CPUPIN_INT, CPUPIN_NMI, CPUPIN_RESET, CPUPIN_M1, CPUPIN_CLK,
       CPUPIN_HALT, CPUPIN_WAIT, CPUPIN_COUNT };

static const t_devSignalDecl cpuSignals[] = {
    { "BUSACK", "Bus acknowledge (CPU has released the bus)", SIG_OUT,   true,  1, false },
    { "BUSRQ",  "Bus request into the CPU",                   SIG_IN,    true,  1, false },
    { "INT",    "Maskable interrupt request",                 SIG_IN,    true,  1, true  },
    { "NMI",    "Non maskable interrupt",                     SIG_IN,    true,  1, true  },
    { "RESET",  "Reset",                                      SIG_IN,    true,  1, false },
    { "M1",     "Opcode fetch",                               SIG_OUT,   true,  1, false },
    { "CLK",    "System clock",                               SIG_OUT,   false, 0, false },
    { "HALT",   "Halt state",                                 SIG_OUT,   true,  1, false },
    { "WAIT",   "Wait request into the CPU",                  SIG_IN,    true,  1, false },
};
#endif

// ---------------------------------------------------------------------------------------------------
// Z80DMA device type binding.
// ---------------------------------------------------------------------------------------------------
#ifdef TARGET_CPU_Z80
enum { DMAPIN_RDY = 0, DMAPIN_BAI, DMAPIN_CE, DMAPIN_WAIT, DMAPIN_IEI, DMAPIN_M1,
       DMAPIN_BUSREQ, DMAPIN_BAO, DMAPIN_IEO, DMAPIN_INT, DMAPIN_COUNT };

static const t_devSignalDecl dmaSignals[] = {
    { "RDY",    "Transfer request from the peripheral",  SIG_IN,  false, 1, false },
    { "BAI",    "Bus acknowledge in",                    SIG_IN,  true,  1, false },
    { "CE",     "Chip enable",                           SIG_IN,  true,  1, false },
    { "WAIT",   "Wait input (when CE/WAIT multiplexed)", SIG_IN,  true,  1, false },
    { "IEI",    "Interrupt priority in",                 SIG_IN,  false, 1, false },
    { "M1",     "Opcode fetch (RETI detect)",            SIG_IN,  true,  1, false },
    { "BUSREQ", "Bus request out",                       SIG_OUT, true,  1, true  },
    { "BAO",    "Bus acknowledge out",                   SIG_OUT, true,  1, false },
    { "IEO",    "Interrupt priority out",                SIG_OUT, false, 1, false },
    { "INT",    "Interrupt request / pulse output",      SIG_OUT, true,  1, true  },
};

static uint8_t dmaDevInit (t_CPU *cpu, t_devInstance *dev);
static void    dmaDevReset(t_CPU *cpu, t_devInstance *dev);
static uint8_t dmaDevRead (t_CPU *cpu, t_devInstance *dev, uint32_t offset);
static void    dmaDevWrite(t_CPU *cpu, t_devInstance *dev, uint32_t offset, uint8_t data);
static void    dmaDevSignal(t_CPU *cpu, t_devInstance *dev, uint8_t pin, bool level);



static void dmaIntState(t_devInstance *dev, bool *pending, bool *inService)
{
    t_Z80DMA *dma = (t_Z80DMA *)dev->ctx;
    *pending   = dma && dma->reqIntr;
    *inService = dma && dma->inService;
}
static uint8_t dmaIntAck(t_devInstance *dev)  { return (Z80DMA_intAck((t_Z80DMA *)dev->ctx)); }
static void    dmaIntReti(t_devInstance *dev) { Z80DMA_intReti((t_Z80DMA *)dev->ctx); }

#endif  // TARGET_CPU_Z80 (Z80DMA)
// ---------------------------------------------------------------------------------------------------
// Z80CTC device type binding.
// ---------------------------------------------------------------------------------------------------
enum { CTCPIN_CLKTRG0 = 0, CTCPIN_CLKTRG1, CTCPIN_CLKTRG2, CTCPIN_CLKTRG3, CTCPIN_IEI,
       CTCPIN_ZCTO0, CTCPIN_ZCTO1, CTCPIN_ZCTO2, CTCPIN_IEO, CTCPIN_INT, CTCPIN_COUNT };

static const t_devSignalDecl ctcSignals[] = {
    { "CLKTRG0", "Channel 0 clock / trigger input", SIG_IN,  false, 0, false },
    { "CLKTRG1", "Channel 1 clock / trigger input", SIG_IN,  false, 0, false },
    { "CLKTRG2", "Channel 2 clock / trigger input", SIG_IN,  false, 0, false },
    { "CLKTRG3", "Channel 3 clock / trigger input", SIG_IN,  false, 0, false },
    { "IEI",     "Interrupt priority in",           SIG_IN,  false, 1, false },
    { "ZCTO0",   "Channel 0 output (time out)",     SIG_OUT, false, 0, false },
    { "ZCTO1",   "Channel 1 output (time out)",     SIG_OUT, false, 0, false },
    { "ZCTO2",   "Channel 2 output (time out)",     SIG_OUT, false, 0, false },
    { "IEO",     "Interrupt priority out",          SIG_OUT, false, 1, false },
    { "INT",     "Interrupt request",               SIG_OUT, true,  1, true  },
};

static void ctcHookZcto(void *ctx, uint8_t channel)
{
    t_devInstance *dev = (t_devInstance *)ctx;

    // The zero count appears as a pulse.  Drive the pin high then low so an edge-sensitive destination
    // (another CTC's CLK/TRG, a DMA RDY) sees a transition it can act on.
    Signal_drive(dev->sigBase + CTCPIN_ZCTO0 + channel, true);
    Signal_drive(dev->sigBase + CTCPIN_ZCTO0 + channel, false);
}

static void ctcHookInt(void *ctx, bool asserted, uint8_t vector)
{
    t_devInstance *dev = (t_devInstance *)ctx;

    (void)vector;
    Signal_drive(dev->sigBase + CTCPIN_INT, !asserted);
    devicesUpdateDaisy();       // /INT is active low.
}

static const t_ctcHooks ctcHookOps = { ctcHookZcto, ctcHookInt };

static uint8_t ctcDevInit(t_CPU *cpu, t_devInstance *dev)
{
    (void)cpu;
    if (g_ctcStateUsed >= DEVICE_MAX)
        return (0);
    dev->ctx = &g_ctcState[g_ctcStateUsed++];
    Z80CTC_init((t_Z80CTC *)dev->ctx, &ctcHookOps, dev);
    return (1);
}

static void ctcDevReset(t_CPU *cpu, t_devInstance *dev)
{
    (void)cpu;
    if (dev->ctx) Z80CTC_reset((t_Z80CTC *)dev->ctx);
}

static uint8_t ctcDevRead(t_CPU *cpu, t_devInstance *dev, uint32_t offset)
{
    (void)cpu;

    // Project the counter to now rather than returning the value the last Core 0 tick left behind.
    // The tick only wakes at zero counts, so without this a Z80 polling the port sees the reload
    // value on nearly every read and concludes the timer is dead - which is exactly what ctctest
    // reported (first and last sample 00, 3 changes in 200).  Z80CTC_peek() has no side effects, so
    // reading here from the Z80 core cannot race the tick on Core 0.
    if (dev->ctx == NULL)
        return (0xFF);
    {
        uint64_t now      = time_us_64();
        uint64_t sinceUs  = (now > g_tickLastUs) ? (now - g_tickLastUs) : 0;
        uint32_t phi      = (uint32_t)((sinceUs * (uint64_t)g_hostClkHz) / 1000000ULL);

        return (Z80CTC_peek((t_Z80CTC *)dev->ctx, (uint8_t)(offset & 3), phi));
    }
}

static void ctcDevWrite(t_CPU *cpu, t_devInstance *dev, uint32_t offset, uint8_t data)
{
    (void)cpu;
    if (dev->ctx) Z80CTC_write((t_Z80CTC *)dev->ctx, (uint8_t)(offset & 3), data);
}

static void ctcDevSignal(t_CPU *cpu, t_devInstance *dev, uint8_t pin, bool level)
{
    (void)cpu;
    if (dev->ctx && pin <= CTCPIN_CLKTRG3)
        Z80CTC_clkTrg((t_Z80CTC *)dev->ctx, pin, level);
}


static void ctcIntState(t_devInstance *dev, bool *pending, bool *inService)
{
    t_Z80CTC *ctc = (t_Z80CTC *)dev->ctx;
    *pending   = ctc && (ctc->intChannel >= 0);
    *inService = ctc && ctc->inService;
}
static uint8_t ctcIntAck(t_devInstance *dev)  { return (Z80CTC_intAck((t_Z80CTC *)dev->ctx)); }
static void    ctcIntReti(t_devInstance *dev) { Z80CTC_intReti((t_Z80CTC *)dev->ctx); }

// ---------------------------------------------------------------------------------------------------
// Z80PIO device type binding.  Port data lines are bidirectional - their runtime direction comes from
// the mode word and the mode 3 I/O select mask.
// ---------------------------------------------------------------------------------------------------
enum { PIOPIN_A0 = 0, PIOPIN_B0 = 8, PIOPIN_ASTB = 16, PIOPIN_BSTB, PIOPIN_IEI,
       PIOPIN_ARDY, PIOPIN_BRDY, PIOPIN_IEO, PIOPIN_INT, PIOPIN_COUNT };

static const t_devSignalDecl pioSignals[] = {
    { "A0", "Port A bit 0", SIG_BIDIR, false, 1, false }, { "A1", "Port A bit 1", SIG_BIDIR, false, 1, false },
    { "A2", "Port A bit 2", SIG_BIDIR, false, 1, false }, { "A3", "Port A bit 3", SIG_BIDIR, false, 1, false },
    { "A4", "Port A bit 4", SIG_BIDIR, false, 1, false }, { "A5", "Port A bit 5", SIG_BIDIR, false, 1, false },
    { "A6", "Port A bit 6", SIG_BIDIR, false, 1, false }, { "A7", "Port A bit 7", SIG_BIDIR, false, 1, false },
    { "B0", "Port B bit 0", SIG_BIDIR, false, 1, false }, { "B1", "Port B bit 1", SIG_BIDIR, false, 1, false },
    { "B2", "Port B bit 2", SIG_BIDIR, false, 1, false }, { "B3", "Port B bit 3", SIG_BIDIR, false, 1, false },
    { "B4", "Port B bit 4", SIG_BIDIR, false, 1, false }, { "B5", "Port B bit 5", SIG_BIDIR, false, 1, false },
    { "B6", "Port B bit 6", SIG_BIDIR, false, 1, false }, { "B7", "Port B bit 7", SIG_BIDIR, false, 1, false },
    { "ASTB", "Port A strobe input",     SIG_IN,  true,  1, false },
    { "BSTB", "Port B strobe input",     SIG_IN,  true,  1, false },
    { "IEI",  "Interrupt priority in",   SIG_IN,  false, 1, false },
    { "ARDY", "Port A ready output",     SIG_OUT, false, 0, false },
    { "BRDY", "Port B ready output",     SIG_OUT, false, 0, false },
    { "IEO",  "Interrupt priority out",  SIG_OUT, false, 1, false },
    { "INT",  "Interrupt request",       SIG_OUT, true,  1, true  },
};

static void pioHookPortOut(void *ctx, uint8_t port, uint8_t value, uint8_t outputMask)
{
    t_devInstance *dev  = (t_devInstance *)ctx;
    int            base = dev->sigBase + (port == PIO_PORT_A ? PIOPIN_A0 : PIOPIN_B0);

    for (uint8_t bit = 0; bit < 8; bit++)
    {
        bool isOut = ((outputMask >> bit) & 1) != 0;
        Signal_setDir(base + bit, isOut);
        if (isOut)
            Signal_drive(base + bit, ((value >> bit) & 1) != 0);
    }
}

static void pioHookRdy(void *ctx, uint8_t port, bool level)
{
    t_devInstance *dev = (t_devInstance *)ctx;
    Signal_drive(dev->sigBase + (port == PIO_PORT_A ? PIOPIN_ARDY : PIOPIN_BRDY), level);
}

static void pioHookInt(void *ctx, bool asserted, uint8_t vector)
{
    t_devInstance *dev = (t_devInstance *)ctx;
    (void)vector;
    Signal_drive(dev->sigBase + PIOPIN_INT, !asserted);
    devicesUpdateDaisy();
}

static const t_pioHooks pioHookOps = { pioHookPortOut, pioHookRdy, pioHookInt };

static uint8_t pioDevInit(t_CPU *cpu, t_devInstance *dev)
{
    (void)cpu;
    if (g_pioStateUsed >= DEVICE_MAX)
        return (0);
    dev->ctx = &g_pioState[g_pioStateUsed++];
    Z80PIO_init((t_Z80PIO *)dev->ctx, &pioHookOps, dev);
    return (1);
}

static void pioDevReset(t_CPU *cpu, t_devInstance *dev)
{
    (void)cpu;
    if (dev->ctx) Z80PIO_reset((t_Z80PIO *)dev->ctx);
}

// Decode: bit 0 selects data/control, bit 1 selects the port (the MZ-8BIO3 style A0=data, A1=channel
// layout).  A card which swaps them can be added as a "layout" key later.
static uint8_t pioDevRead(t_CPU *cpu, t_devInstance *dev, uint32_t offset)
{
    uint8_t port = (uint8_t)((offset >> 1) & 1);
    (void)cpu;
    if (!dev->ctx)
        return (0xFF);
    return ((offset & 1) ? Z80PIO_readControl((t_Z80PIO *)dev->ctx, port)
                         : Z80PIO_readData((t_Z80PIO *)dev->ctx, port));
}

static void pioDevWrite(t_CPU *cpu, t_devInstance *dev, uint32_t offset, uint8_t data)
{
    uint8_t port = (uint8_t)((offset >> 1) & 1);
    (void)cpu;
    if (!dev->ctx)
        return;
    if (offset & 1) Z80PIO_writeControl((t_Z80PIO *)dev->ctx, port, data);
    else            Z80PIO_writeData((t_Z80PIO *)dev->ctx, port, data);
}

static void pioDevSignal(t_CPU *cpu, t_devInstance *dev, uint8_t pin, bool level)
{
    t_Z80PIO *pio = (t_Z80PIO *)dev->ctx;
    (void)cpu;

    if (pio == NULL)
        return;

    if (pin < PIOPIN_B0)            Z80PIO_setInputBit(pio, PIO_PORT_A, pin, level);
    else if (pin < PIOPIN_ASTB)     Z80PIO_setInputBit(pio, PIO_PORT_B, (uint8_t)(pin - PIOPIN_B0), level);
    else if (pin == PIOPIN_ASTB)    Z80PIO_setStrobe(pio, PIO_PORT_A, level);
    else if (pin == PIOPIN_BSTB)    Z80PIO_setStrobe(pio, PIO_PORT_B, level);
}

// ---------------------------------------------------------------------------------------------------
// SignalPort: eight signals mapped onto a Z80 address.  A read samples the sources named in "in", a
// write drives the destinations named in "out".  This is how Z80 code reaches the netlist on a board
// with no spare GPIO, and it is what makes the interlink testable from a test program.
// ---------------------------------------------------------------------------------------------------
enum { SPPIN_IN0 = 0, SPPIN_OUT0 = 8, SPPIN_COUNT = 16 };

static const t_devSignalDecl spSignals[] = {
    { "IN0", "Bit 0 read by the Z80", SIG_IN, false, 0, false },
    { "IN1", "Bit 1 read by the Z80", SIG_IN, false, 0, false },
    { "IN2", "Bit 2 read by the Z80", SIG_IN, false, 0, false },
    { "IN3", "Bit 3 read by the Z80", SIG_IN, false, 0, false },
    { "IN4", "Bit 4 read by the Z80", SIG_IN, false, 0, false },
    { "IN5", "Bit 5 read by the Z80", SIG_IN, false, 0, false },
    { "IN6", "Bit 6 read by the Z80", SIG_IN, false, 0, false },
    { "IN7", "Bit 7 read by the Z80", SIG_IN, false, 0, false },
    { "OUT0", "Bit 0 driven by the Z80", SIG_OUT, false, 0, false },
    { "OUT1", "Bit 1 driven by the Z80", SIG_OUT, false, 0, false },
    { "OUT2", "Bit 2 driven by the Z80", SIG_OUT, false, 0, false },
    { "OUT3", "Bit 3 driven by the Z80", SIG_OUT, false, 0, false },
    { "OUT4", "Bit 4 driven by the Z80", SIG_OUT, false, 0, false },
    { "OUT5", "Bit 5 driven by the Z80", SIG_OUT, false, 0, false },
    { "OUT6", "Bit 6 driven by the Z80", SIG_OUT, false, 0, false },
    { "OUT7", "Bit 7 driven by the Z80", SIG_OUT, false, 0, false },
};

// A read returns the level of IN0..IN7; a write drives OUT0..OUT7.  All wiring is done in the
// interlink like any other device, so there is nothing device specific to configure.
static uint8_t spDevRead(t_CPU *cpu, t_devInstance *dev, uint32_t offset)
{
    uint8_t v = 0;

    (void)cpu; (void)offset;
    for (int i = 0; i < 8; i++)
    {
        if (Signal_level(dev->sigBase + SPPIN_IN0 + i))
            v |= (uint8_t)(1u << i);
    }
    return (v);
}

static void spDevWrite(t_CPU *cpu, t_devInstance *dev, uint32_t offset, uint8_t data)
{
    (void)cpu; (void)offset;
    for (int i = 0; i < 8; i++)
        Signal_drive(dev->sigBase + SPPIN_OUT0 + i, ((data >> i) & 1) != 0);
}



static void pioIntState(t_devInstance *dev, bool *pending, bool *inService)
{
    t_Z80PIO *pio = (t_Z80PIO *)dev->ctx;
    *pending   = pio && (pio->intPort >= 0);
    *inService = pio && pio->inService;
}
static uint8_t pioIntAck(t_devInstance *dev)  { return (Z80PIO_intAck((t_Z80PIO *)dev->ctx)); }
static void    pioIntReti(t_devInstance *dev) { Z80PIO_intReti((t_Z80PIO *)dev->ctx); }

// ---------------------------------------------------------------------------------------------------
// Intel 8253 / 8254 programmable interval timer.
// ---------------------------------------------------------------------------------------------------
enum { PITPIN_GATE0 = 0, PITPIN_GATE1, PITPIN_GATE2, PITPIN_OUT0, PITPIN_OUT1, PITPIN_OUT2,
       PITPIN_COUNT };

static const t_devSignalDecl pitSignals[] = {
    { "GATE0", "Counter 0 gate input",   SIG_IN,  false, 1, false },
    { "GATE1", "Counter 1 gate input",   SIG_IN,  false, 1, false },
    { "GATE2", "Counter 2 gate input",   SIG_IN,  false, 1, false },
    { "OUT0",  "Counter 0 output",       SIG_OUT, false, 1, false },
    { "OUT1",  "Counter 1 output",       SIG_OUT, false, 1, false },
    { "OUT2",  "Counter 2 output",       SIG_OUT, false, 1, false },
};

static void pitHookOut(int counter, bool level, void *ctx)
{
    t_devInstance *dev = (t_devInstance *)ctx;
    Signal_drive(dev->sigBase + PITPIN_OUT0 + counter, level);
}

static uint8_t pitDevInit(t_CPU *cpu, t_devInstance *dev)
{
    cJSON   *j;
    uint32_t clockHz = 1000000;

    (void)cpu;
    if (g_pitStateUsed >= DEVICE_MAX)
        return (0);

    // The counter clock is a property of the board, not of the chip, so it is configurable.  1.0 MHz
    // is a common default; the Sharp MZ series feeds its 8253 with 895 kHz.
    j = cJSON_GetObjectItem((cJSON *)dev->json, "clockhz");
    if (cJSON_IsNumber(j) && j->valuedouble > 0)
        clockHz = (uint32_t)j->valuedouble;

    dev->ctx = &g_pitState[g_pitStateUsed++];
    PIT8253_init((t_PIT8253 *)dev->ctx, clockHz);
    PIT8253_setOutputCallback((t_PIT8253 *)dev->ctx, pitHookOut, dev);
    return (1);
}

static void pitDevReset(t_CPU *cpu, t_devInstance *dev)
{
    (void)cpu;
    if (dev->ctx) PIT8253_reset((t_PIT8253 *)dev->ctx);
}

static uint8_t pitDevRead(t_CPU *cpu, t_devInstance *dev, uint32_t offset)
{
    (void)cpu;
    return (dev->ctx ? PIT8253_IO((t_PIT8253 *)dev->ctx, true, (uint8_t)(offset & 3), 0) : 0xFF);
}

static void pitDevWrite(t_CPU *cpu, t_devInstance *dev, uint32_t offset, uint8_t data)
{
    (void)cpu;
    if (dev->ctx) PIT8253_IO((t_PIT8253 *)dev->ctx, false, (uint8_t)(offset & 3), data);
}

static void pitDevSignal(t_CPU *cpu, t_devInstance *dev, uint8_t pin, bool level)
{
    (void)cpu;
    if (dev->ctx && pin <= PITPIN_GATE2)
        PIT8253_setGate((t_PIT8253 *)dev->ctx, pin, level);
}

// ---------------------------------------------------------------------------------------------------
// Intel 8255 programmable peripheral interface.  All 24 port bits are exposed; their runtime direction
// follows the control word, exactly as with the Z80 PIO.
// ---------------------------------------------------------------------------------------------------
enum { PPIPIN_PA0 = 0, PPIPIN_PB0 = 8, PPIPIN_PC0 = 16, PPIPIN_COUNT = 24 };

static const t_devSignalDecl ppiSignals[] = {
    { "PA0", "Port A bit 0", SIG_BIDIR, false, 1, false }, { "PA1", "Port A bit 1", SIG_BIDIR, false, 1, false },
    { "PA2", "Port A bit 2", SIG_BIDIR, false, 1, false }, { "PA3", "Port A bit 3", SIG_BIDIR, false, 1, false },
    { "PA4", "Port A bit 4", SIG_BIDIR, false, 1, false }, { "PA5", "Port A bit 5", SIG_BIDIR, false, 1, false },
    { "PA6", "Port A bit 6", SIG_BIDIR, false, 1, false }, { "PA7", "Port A bit 7", SIG_BIDIR, false, 1, false },
    { "PB0", "Port B bit 0", SIG_BIDIR, false, 1, false }, { "PB1", "Port B bit 1", SIG_BIDIR, false, 1, false },
    { "PB2", "Port B bit 2", SIG_BIDIR, false, 1, false }, { "PB3", "Port B bit 3", SIG_BIDIR, false, 1, false },
    { "PB4", "Port B bit 4", SIG_BIDIR, false, 1, false }, { "PB5", "Port B bit 5", SIG_BIDIR, false, 1, false },
    { "PB6", "Port B bit 6", SIG_BIDIR, false, 1, false }, { "PB7", "Port B bit 7", SIG_BIDIR, false, 1, false },
    { "PC0", "Port C bit 0", SIG_BIDIR, false, 1, false }, { "PC1", "Port C bit 1", SIG_BIDIR, false, 1, false },
    { "PC2", "Port C bit 2", SIG_BIDIR, false, 1, false }, { "PC3", "Port C bit 3", SIG_BIDIR, false, 1, false },
    { "PC4", "Port C bit 4", SIG_BIDIR, false, 1, false }, { "PC5", "Port C bit 5", SIG_BIDIR, false, 1, false },
    { "PC6", "Port C bit 6", SIG_BIDIR, false, 1, false }, { "PC7", "Port C bit 7", SIG_BIDIR, false, 1, false },
};

// The 8255 tells us a port changed; publish each bit which the chip is currently driving.
static void ppiHookOut(t_PPIPort port, uint8_t value, int bit, int state, void *ctx)
{
    t_devInstance *dev  = (t_devInstance *)ctx;
    t_PPI8255     *ppi  = (t_PPI8255 *)dev->ctx;
    int            base;
    bool           isOut;

    (void)bit; (void)state;

    switch (port)
    {
    case PPI_PORT_A: base = PPIPIN_PA0; isOut = !ppi->portAInput; break;
    case PPI_PORT_B: base = PPIPIN_PB0; isOut = !ppi->portBInput; break;
    default:         base = PPIPIN_PC0; isOut = true;             break;   // Port C is split; see below.
    }

    for (int b = 0; b < 8; b++)
    {
        bool driven = isOut;

        // Port C's two halves have independent directions.
        if (port == PPI_PORT_C)
            driven = (b < 4) ? !ppi->portCLowerInput : !ppi->portCUpperInput;

        Signal_setDir(dev->sigBase + base + b, driven);
        if (driven)
            Signal_drive(dev->sigBase + base + b, ((value >> b) & 1) != 0);
    }
}

static uint8_t ppiDevInit(t_CPU *cpu, t_devInstance *dev)
{
    (void)cpu;
    if (g_ppiStateUsed >= DEVICE_MAX)
        return (0);
    dev->ctx = &g_ppiState[g_ppiStateUsed++];
    PPI8255_init((t_PPI8255 *)dev->ctx);
    PPI8255_setOutputCallback((t_PPI8255 *)dev->ctx, ppiHookOut, dev);
    return (1);
}

static void ppiDevReset(t_CPU *cpu, t_devInstance *dev)
{
    (void)cpu;
    if (dev->ctx) PPI8255_reset((t_PPI8255 *)dev->ctx);
}

static uint8_t ppiDevRead(t_CPU *cpu, t_devInstance *dev, uint32_t offset)
{
    (void)cpu;
    return (dev->ctx ? PPI8255_IO((t_PPI8255 *)dev->ctx, true, (uint8_t)(offset & 3), 0) : 0xFF);
}

static void ppiDevWrite(t_CPU *cpu, t_devInstance *dev, uint32_t offset, uint8_t data)
{
    (void)cpu;
    if (dev->ctx) PPI8255_IO((t_PPI8255 *)dev->ctx, false, (uint8_t)(offset & 3), data);
}

// An input pin changed - fold it into the port's input latch.
static void ppiDevSignal(t_CPU *cpu, t_devInstance *dev, uint8_t pin, bool level)
{
    t_PPI8255 *ppi = (t_PPI8255 *)dev->ctx;
    t_PPIPort  port;
    uint8_t    bit;
    uint8_t    cur;

    (void)cpu;
    if (ppi == NULL || pin >= PPIPIN_COUNT)
        return;

    if (pin < PPIPIN_PB0)      { port = PPI_PORT_A; bit = pin; }
    else if (pin < PPIPIN_PC0) { port = PPI_PORT_B; bit = (uint8_t)(pin - PPIPIN_PB0); }
    else                       { port = PPI_PORT_C; bit = (uint8_t)(pin - PPIPIN_PC0); }

    cur = PPI8255_getOutput(ppi, port);
    if (level) cur |=  (uint8_t)(1u << bit);
    else       cur &= (uint8_t)~(1u << bit);

    PPI8255_injectInput(ppi, port, cur);
}


#ifdef TARGET_CPU_Z80
// ---------------------------------------------------------------------------------------------------
// Western Digital WD1773 floppy disk controller, as used by the Sharp MZ-1E05 and similar cards.
//
// The chip model, the Extended DSK (CPC) and D88 image parsers and the asynchronous SD card path all
// already exist in drivers/Sharp/WD1773.c - this is the wrapper which turns them into a device that
// can be dropped into any design. There is no physical medium: the "disk" is an image file held on the
// ESP32's SD card, read and written through the existing inter-core request queues.
//
// Register map, following the MZ-1E05 so that its software works unchanged:
//   +0  status (read) / command (write)
//   +1  track register
//   +2  sector register
//   +3  data register
//   +4  drive select and motor  (write: D1:D0 drive, D2 enable, D7 motor)
//   +5  side select             (write: D0 head)
//   +6  density select          (write: D0 = 1 selects single density / FM)
//   +7  reserved (reads the status register)
//
// DRQ is exposed as a pin, so wiring fdc0.DRQ to a Z80DMA's RDY gives DMA driven disk transfers - the
// combination the real hardware used.
// ---------------------------------------------------------------------------------------------------
enum { FDCPIN_DDEN = 0, FDCPIN_WPRT, FDCPIN_INTRQ, FDCPIN_DRQ, FDCPIN_MOTOR, FDCPIN_COUNT };

static const t_devSignalDecl fdcSignals[] = {
    { "DDEN",  "Double density select input",  SIG_IN,  true,  1, false },
    { "WPRT",  "Write protect input",          SIG_IN,  true,  1, false },
    { "INTRQ", "Interrupt request output",     SIG_OUT, false, 0, false },
    { "DRQ",   "Data request output",          SIG_OUT, false, 0, false },
    { "MOTOR", "Motor on output",              SIG_OUT, false, 0, false },
};

// Publish the controller's output pins.  Called after every register access, which is when the chip's
// state can have changed.
static void fdcPublish(t_devInstance *dev)
{
    Signal_drive(dev->sigBase + FDCPIN_INTRQ, g_fdcState.intrq);
    Signal_drive(dev->sigBase + FDCPIN_DRQ,   g_fdcState.drq);
    Signal_drive(dev->sigBase + FDCPIN_MOTOR, g_fdcState.motorOn);
}

static uint8_t fdcDevInit(t_CPU *cpu, t_devInstance *dev)
{
    cJSON   *j;
    int      machine  = MZ_700;
    int      drives   = 1;
    int      bufSize;
    size_t   freeHeap;

    if (g_fdcUsed)
    {
        debugf("WD1773: only one controller instance is supported\r\n");
        return (0);
    }

    // Geometry follows a machine type, exactly as the interface cards do.
    j = cJSON_GetObjectItem((cJSON *)dev->json, "machine");
    if (cJSON_IsString(j))
    {
        if      (strcasecmp(j->valuestring, "MZ-80B")  == 0) machine = MZ_80B;
        else if (strcasecmp(j->valuestring, "MZ-2500") == 0) machine = MZ_2500;
        else                                                 machine = MZ_700;
    }

    j = cJSON_GetObjectItem((cJSON *)dev->json, "drives");
    if (cJSON_IsNumber(j) && j->valueint >= 1 && j->valueint <= FDC_MAX_DRIVES)
        drives = j->valueint;

    // Image file names, one per drive.
    memset(g_fdcName, 0, sizeof(g_fdcName));
    j = cJSON_GetObjectItem((cJSON *)dev->json, "file");
    if (cJSON_IsArray(j))
    {
        int n = cJSON_GetArraySize(j);
        for (int i = 0; i < n && i < FDC_MAX_DRIVES; i++)
        {
            cJSON *e = cJSON_GetArrayItem(j, i);
            if (cJSON_IsString(e) && e->valuestring[0] != '\0')
                g_fdcName[i] = strdup(e->valuestring);
        }
    }
    else if (cJSON_IsString(j) && j->valuestring[0] != '\0')
    {
        g_fdcName[0] = strdup(j->valuestring);
    }

    // A buffer large enough for the biggest image this geometry can produce, plus headroom for an
    // Extended DSK's per-track overhead.  Cap the drive count to what the heap can actually hold -
    // calloc() panics rather than returning NULL under the SDK default, so it must be checked first.
    bufSize  = wd1773_getDiskSize(&g_fdcState, machine);
    bufSize += bufSize / 8;

    {
        extern char  __HeapLimit;
        char        *heapBrk = (char *)sbrk(0);
        const size_t reserve = 384u * 1024u;   // Headroom for WiFi/ESP/dir-cache allocations.
        int          fit;

        freeHeap = (heapBrk && heapBrk < &__HeapLimit) ? (size_t)(&__HeapLimit - heapBrk) : 0;

        if (bufSize <= 0 || freeHeap < (size_t)bufSize)
            fit = 0;
        else if (freeHeap <= reserve + (size_t)bufSize)
            fit = 1;
        else
            fit = (int)((freeHeap - reserve) / (size_t)bufSize);

        if (drives > fit)
        {
            debugf("WD1773: heap fits %d of %d drive(s) (%uKB free, %dKB each)\r\n",
                   fit, drives, (unsigned)(freeHeap / 1024u), bufSize / 1024);
            drives = fit;
        }
    }

    if (drives <= 0)
    {
        debugf("WD1773: not enough memory for a disk image buffer\r\n");
        return (0);
    }

    g_fdcBuf = (uint8_t *)calloc((size_t)drives, (size_t)bufSize);
    if (g_fdcBuf == NULL)
        return (0);

    g_fdcBufPerDrive = (uint32_t)bufSize;
    g_fdcDrives      = drives;
    g_fdcCurDrive    = 0;
    dev->ctx         = &g_fdcState;

    if (!wd1773_init(&g_fdcState, &cpu->requestQueue, &cpu->responseQueue,
                     g_fdcName[0], g_fdcBuf, (uint32_t)bufSize, machine))
    {
        free(g_fdcBuf);
        g_fdcBuf = NULL;
        return (0);
    }

    g_fdcUsed = true;

    // Tell the host how many slots the web GUI should offer.
    cpu->floppyDriveCount = drives;
    cpu->floppyReal       = false;

    debugf("WD1773: %d drive(s), %dKB buffer each, image '%s'\r\n",
           drives, bufSize / 1024, g_fdcName[0] ? g_fdcName[0] : "(none)");
    return (1);
}

static void fdcDevReset(t_CPU *cpu, t_devInstance *dev)
{
    (void)cpu;
    if (dev->ctx == NULL)
        return;

    g_fdcState.trackReg    = 0;
    g_fdcState.sectorReg   = 1;
    g_fdcState.currentTrack = 0;
    g_fdcState.currentHead  = 0;
    g_fdcState.busy        = false;
    g_fdcState.drq         = false;
    g_fdcState.intrq       = false;
    wd1773_clearStatusFlags(&g_fdcState);
    fdcPublish(dev);
}

static uint8_t fdcDevRead(t_CPU *cpu, t_devInstance *dev, uint32_t offset)
{
    uint8_t result;

    (void)cpu;
    if (dev->ctx == NULL)
        return (0xFF);

    // Drain any completed SD card work before the Z80 looks at the status register - this is the point
    // at which software polls for completion.
    wd1773_processResponses(&g_fdcState);

    switch (offset & 7)
    {
    case 0: case 1: case 2: case 3:
        result = wd1773_read(&g_fdcState, (uint8_t)(offset & 3));
        break;

    case 7:
        result = wd1773_read(&g_fdcState, 0);
        break;

    default:
        result = 0xFF;                     // The control latches are write only.
        break;
    }

    fdcPublish(dev);
    return (result);
}

static void fdcDevWrite(t_CPU *cpu, t_devInstance *dev, uint32_t offset, uint8_t data)
{
    (void)cpu;
    if (dev->ctx == NULL)
        return;

    switch (offset & 7)
    {
    case 0: case 1: case 2: case 3:
        wd1773_write(&g_fdcState, (uint8_t)(offset & 3), data);
        break;

    case 4:                                // Drive select and motor.
    {
        int  drive    = data & 0x03;
        bool motorNow = (data & 0x80) != 0;

        if (drive < g_fdcDrives && drive != g_fdcCurDrive)
        {
            // Point the controller at that drive's own image buffer, as the cards do.
            g_fdcCurDrive       = drive;
            g_fdcState.diskImage = g_fdcBuf + (uint32_t)drive * g_fdcBufPerDrive;
            g_fdcState.diskNo    = drive;
            if (g_fdcName[drive])
                wd1773_changeDisk(&g_fdcState, g_fdcName[drive], drive);
        }

        if (motorNow && !g_fdcState.motorOn)
            g_fdcState.motorStartTime = get_absolute_time();
        g_fdcState.motorOn = motorNow;
        break;
    }

    case 5:                                // Side select.
        wd1773_setHead(&g_fdcState, (uint8_t)(data & 1));
        break;

    case 6:                                // Density select: D0 set selects single density (FM).
        wd1773_setDensity(&g_fdcState, (uint8_t)(data & 1));
        break;

    default:
        break;
    }

    fdcPublish(dev);
}

static void fdcDevSignal(t_CPU *cpu, t_devInstance *dev, uint8_t pin, bool level)
{
    (void)cpu;
    if (dev->ctx == NULL)
        return;

    if (pin == FDCPIN_DDEN)
        wd1773_setDensity(&g_fdcState, level ? 0 : 1);      // /DDEN low selects double density (MFM).
    else if (pin == FDCPIN_WPRT)
        g_fdcState.writeProtect = !level;                   // /WPRT is active low.
}

// Background progress for the asynchronous SD card path, and keep the output pins current so anything
// wired to DRQ or INTRQ sees a change even when the Z80 is not touching the registers.
static void fdcDevPoll(t_CPU *cpu, t_devInstance *dev)
{
    (void)cpu;
    if (dev->ctx == NULL)
        return;
    wd1773_processResponses(&g_fdcState);
    fdcPublish(dev);
}


// ---------------------------------------------------------------------------------------------------
// Serial and printer devices.
//
// All of them move bytes rather than levels, so each claims a USB CDC channel and the Core 0 USB
// service shuttles characters between that channel and the chip's rings.  The pump hook is shared with
// whatever else may already be using it (the RS-232C interface cards), so it is chained, not replaced.
#endif  // TARGET_CPU_Z80 (WD1773)
// ---------------------------------------------------------------------------------------------------

// Allocate an interrupt level slot for a serial chip.
static volatile bool *serialIntSlot(void)
{
    if (g_serialIntUsed >= DEVICE_MAX)
        return (NULL);
    g_serialInt[g_serialIntUsed] = false;
    return (&g_serialInt[g_serialIntUsed++]);
}

// Read the CDC channel a device should use, defaulting to the printer channel for a Centronics port.
static int devCdcChannel(t_devInstance *dev, int fallback)
{
    // Bound by CFG_TUD_CDC, not by the size of some other array: a channel TinyUSB never allocated
    // would be passed straight to tud_cdc_n_*(), which indexes its interface table without checking.
    cJSON *j = cJSON_GetObjectItem((cJSON *)dev->json, "usb");
    if (cJSON_IsNumber(j))
    {
        if (j->valueint >= 0 && j->valueint < CFG_TUD_CDC)
            return (j->valueint);
        debugf("Devices: '%s' usb channel %d out of range (0-%d), using %d\r\n",
               dev->id, j->valueint, CFG_TUD_CDC - 1, fallback);
    }
    return (fallback);
}

static void devClaimCdc(t_devInstance *dev, int itf, int devIdx)
{
    if (itf >= 0 && itf < CFG_TUD_CDC)
    {
        if (g_cdcOwner[itf] >= 0)
            debugf("Devices: USB channel %d already claimed, '%s' will share it\r\n", itf, dev->id);
        g_cdcOwner[itf] = (int8_t)devIdx;
    }
}

// ---- MC6850 / 68B50 ACIA ---------------------------------------------------------------------------
enum { ACIAPIN_DCD = 0, ACIAPIN_CTS, ACIAPIN_RTS, ACIAPIN_IRQ, ACIAPIN_COUNT };

static const t_devSignalDecl aciaSignals[] = {
    { "DCD", "Data carrier detect input", SIG_IN,  true,  0, false },
    { "CTS", "Clear to send input",       SIG_IN,  true,  0, false },
    { "RTS", "Request to send output",    SIG_OUT, true,  1, false },
    { "IRQ", "Interrupt request output",  SIG_OUT, true,  1, true  },
};

static uint8_t aciaDevInit(t_CPU *cpu, t_devInstance *dev)
{
    (void)cpu;
    if (g_aciaStateUsed >= DEVICE_SERIAL_MAX)
        return (0);
    dev->ctx = &g_aciaState[g_aciaStateUsed++];
    MC6850_init((t_MC6850 *)dev->ctx, serialIntSlot());
    return (1);
}

static void aciaDevReset(t_CPU *cpu, t_devInstance *dev)
{
    (void)cpu;
    if (dev->ctx) MC6850_reset((t_MC6850 *)dev->ctx);
}

static uint8_t aciaDevRead(t_CPU *cpu, t_devInstance *dev, uint32_t offset)
{
    (void)cpu;
    return (dev->ctx ? MC6850_read((t_MC6850 *)dev->ctx, (uint8_t)(offset & 1)) : 0xFF);
}

static void aciaDevWrite(t_CPU *cpu, t_devInstance *dev, uint32_t offset, uint8_t data)
{
    (void)cpu;
    if (dev->ctx) MC6850_write((t_MC6850 *)dev->ctx, (uint8_t)(offset & 1), data);
}

static void aciaDevSignal(t_CPU *cpu, t_devInstance *dev, uint8_t pin, bool level)
{
    t_MC6850 *a = (t_MC6850 *)dev->ctx;
    (void)cpu;
    if (a == NULL) return;
    // The register bits are active high, the pins active low.
    if (pin == ACIAPIN_DCD) MC6850_setModem(a, !level, a->cts);
    if (pin == ACIAPIN_CTS) MC6850_setModem(a, a->dcd, !level);
}

static void aciaDevPoll(t_CPU *cpu, t_devInstance *dev)
{
    t_MC6850 *a = (t_MC6850 *)dev->ctx;
    (void)cpu;
    if (a == NULL) return;
    Signal_drive(dev->sigBase + ACIAPIN_IRQ, !(a->intLine && *a->intLine));
    Signal_drive(dev->sigBase + ACIAPIN_RTS, (a->control & ACIA_CR_TXCTL) == 0x40);
}

// ---- Intel 8251 USART ------------------------------------------------------------------------------
enum { USARTPIN_DSR = 0, USARTPIN_CTS, USARTPIN_DTR, USARTPIN_RTS, USARTPIN_TXRDY, USARTPIN_RXRDY,
       USARTPIN_INT, USARTPIN_COUNT };

static const t_devSignalDecl usartSignals[] = {
    { "DSR",   "Data set ready input",      SIG_IN,  true,  0, false },
    { "CTS",   "Clear to send input",       SIG_IN,  true,  0, false },
    { "DTR",   "Data terminal ready output",SIG_OUT, true,  1, false },
    { "RTS",   "Request to send output",    SIG_OUT, true,  1, false },
    { "TXRDY", "Transmitter ready output",  SIG_OUT, false, 0, false },
    { "RXRDY", "Receiver ready output",     SIG_OUT, false, 0, false },
    { "INT",   "Interrupt request output",  SIG_OUT, true,  1, true  },
};

static uint8_t usartDevInit(t_CPU *cpu, t_devInstance *dev)
{
    (void)cpu;
    if (g_usartStateUsed >= DEVICE_SERIAL_MAX)
        return (0);
    dev->ctx = &g_usartState[g_usartStateUsed++];
    I8251_init((t_I8251 *)dev->ctx, serialIntSlot());
    return (1);
}

static void usartDevReset(t_CPU *cpu, t_devInstance *dev)
{
    (void)cpu;
    if (dev->ctx) I8251_reset((t_I8251 *)dev->ctx);
}

// The 8251 puts data at the even address and control/status at the odd one.
static uint8_t usartDevRead(t_CPU *cpu, t_devInstance *dev, uint32_t offset)
{
    (void)cpu;
    return (dev->ctx ? I8251_read((t_I8251 *)dev->ctx, (uint8_t)(offset & 1)) : 0xFF);
}

static void usartDevWrite(t_CPU *cpu, t_devInstance *dev, uint32_t offset, uint8_t data)
{
    (void)cpu;
    if (dev->ctx) I8251_write((t_I8251 *)dev->ctx, (uint8_t)(offset & 1), data);
}

static void usartDevSignal(t_CPU *cpu, t_devInstance *dev, uint8_t pin, bool level)
{
    t_I8251 *u = (t_I8251 *)dev->ctx;
    (void)cpu;
    if (u == NULL) return;
    if (pin == USARTPIN_DSR) I8251_setModem(u, !level, u->cts);
    if (pin == USARTPIN_CTS) I8251_setModem(u, u->dsr, !level);
}

static void usartDevPoll(t_CPU *cpu, t_devInstance *dev)
{
    t_I8251 *u = (t_I8251 *)dev->ctx;
    (void)cpu;
    if (u == NULL) return;
    Signal_drive(dev->sigBase + USARTPIN_TXRDY, (u->status & I8251_ST_TXRDY) != 0);
    Signal_drive(dev->sigBase + USARTPIN_RXRDY, (u->status & I8251_ST_RXRDY) != 0);
    Signal_drive(dev->sigBase + USARTPIN_INT,   !(u->intLine && *u->intLine));
    Signal_drive(dev->sigBase + USARTPIN_DTR,   !(u->command & I8251_CMD_DTR));
    Signal_drive(dev->sigBase + USARTPIN_RTS,   !(u->command & I8251_CMD_RTS));
}

// ---- Z80 DART (Z8470) ------------------------------------------------------------------------------
// The DART is the SIO without the synchronous modes.  Over a USB channel that difference does not
// arise, so it shares the SIO chip model exactly as the design intends - one IC, two device faces.
enum { DARTPIN_DCDA = 0, DARTPIN_CTSA, DARTPIN_RIA, DARTPIN_DCDB, DARTPIN_CTSB, DARTPIN_RIB,
       DARTPIN_RTSA, DARTPIN_DTRA, DARTPIN_RTSB, DARTPIN_DTRB, DARTPIN_IEI, DARTPIN_IEO,
       DARTPIN_INT, DARTPIN_COUNT };

static const t_devSignalDecl dartSignals[] = {
    { "DCDA", "Channel A carrier detect",  SIG_IN,  true,  0, false },
    { "CTSA", "Channel A clear to send",   SIG_IN,  true,  0, false },
    { "RIA",  "Channel A ring indicator",  SIG_IN,  true,  1, false },
    { "DCDB", "Channel B carrier detect",  SIG_IN,  true,  0, false },
    { "CTSB", "Channel B clear to send",   SIG_IN,  true,  0, false },
    { "RIB",  "Channel B ring indicator",  SIG_IN,  true,  1, false },
    { "RTSA", "Channel A request to send", SIG_OUT, true,  1, false },
    { "DTRA", "Channel A data terminal ready", SIG_OUT, true, 1, false },
    { "RTSB", "Channel B request to send", SIG_OUT, true,  1, false },
    { "DTRB", "Channel B data terminal ready", SIG_OUT, true, 1, false },
    { "IEI",  "Interrupt priority in",     SIG_IN,  false, 1, false },
    { "IEO",  "Interrupt priority out",    SIG_OUT, false, 1, false },
    { "INT",  "Interrupt request output",  SIG_OUT, true,  1, true  },
};

static uint8_t dartDevInit(t_CPU *cpu, t_devInstance *dev)
{
    (void)cpu;
    if (g_dartStateUsed >= DEVICE_SERIAL_MAX)
        return (0);
    dev->ctx = &g_dartState[g_dartStateUsed++];
    Z80SIO_init((t_Z80SIO *)dev->ctx, serialIntSlot(), 0);
    return (1);
}

static void dartDevReset(t_CPU *cpu, t_devInstance *dev)
{
    (void)cpu;
    if (dev->ctx) Z80SIO_reset((t_Z80SIO *)dev->ctx);
}

static uint8_t dartDevRead(t_CPU *cpu, t_devInstance *dev, uint32_t offset)
{
    (void)cpu;
    return (dev->ctx ? Z80SIO_read((t_Z80SIO *)dev->ctx, (uint8_t)(offset & 3)) : 0xFF);
}

static void dartDevWrite(t_CPU *cpu, t_devInstance *dev, uint32_t offset, uint8_t data)
{
    (void)cpu;
    if (dev->ctx) Z80SIO_write((t_Z80SIO *)dev->ctx, (uint8_t)(offset & 3), data);
}

static void dartDevSignal(t_CPU *cpu, t_devInstance *dev, uint8_t pin, bool level)
{
    t_Z80SIO *sio = (t_Z80SIO *)dev->ctx;
    (void)cpu;
    if (sio == NULL) return;

    switch (pin)
    {
    case DARTPIN_DCDA: Z80SIO_setModem(sio, SIO_CH_A, !level, sio->ch[SIO_CH_A].cts); break;
    case DARTPIN_CTSA: Z80SIO_setModem(sio, SIO_CH_A, sio->ch[SIO_CH_A].dcd, !level); break;
    case DARTPIN_DCDB: Z80SIO_setModem(sio, SIO_CH_B, !level, sio->ch[SIO_CH_B].cts); break;
    case DARTPIN_CTSB: Z80SIO_setModem(sio, SIO_CH_B, sio->ch[SIO_CH_B].dcd, !level); break;
    default: break;
    }
}

static void dartDevPoll(t_CPU *cpu, t_devInstance *dev)
{
    t_Z80SIO *sio = (t_Z80SIO *)dev->ctx;
    (void)cpu;
    if (sio == NULL) return;
    Signal_drive(dev->sigBase + DARTPIN_INT,  !(sio->intLine && *sio->intLine));
    Signal_drive(dev->sigBase + DARTPIN_RTSA, !(sio->ch[SIO_CH_A].wr[5] & 0x02));
    Signal_drive(dev->sigBase + DARTPIN_DTRA, !(sio->ch[SIO_CH_A].wr[5] & 0x80));
    Signal_drive(dev->sigBase + DARTPIN_RTSB, !(sio->ch[SIO_CH_B].wr[5] & 0x02));
    Signal_drive(dev->sigBase + DARTPIN_DTRB, !(sio->ch[SIO_CH_B].wr[5] & 0x80));
}

static void dartIntState(t_devInstance *dev, bool *pending, bool *inService)
{
    t_Z80SIO *sio = (t_Z80SIO *)dev->ctx;
    *pending   = sio && sio->intLine && *sio->intLine;
    *inService = sio && (sio->iusSp > 0);
}
static uint8_t dartIntAck(t_devInstance *dev)  { return (Z80SIO_intAck((t_Z80SIO *)dev->ctx)); }
static void    dartIntReti(t_devInstance *dev) { Z80SIO_intReti((t_Z80SIO *)dev->ctx); }

// ---- MSM5832 real time clock -----------------------------------------------------------------------
enum { RTCPIN_HOLD = 0, RTCPIN_COUNT };

static const t_devSignalDecl rtcSignals[] = {
    { "HOLD", "Freeze the readable registers", SIG_IN, false, 0, false },
};

static uint8_t rtcDevInit(t_CPU *cpu, t_devInstance *dev)
{
    cJSON *j;
    bool   mode24 = true;

    (void)cpu;
    if (g_rtcStateUsed >= DEVICE_MAX)
        return (0);

    j = cJSON_GetObjectItem((cJSON *)dev->json, "hours");
    if (cJSON_IsNumber(j) && j->valueint == 12)
        mode24 = false;

    dev->ctx = &g_rtcState[g_rtcStateUsed++];
    MSM5832_init((t_MSM5832 *)dev->ctx, mode24);
    return (1);
}

static void rtcDevReset(t_CPU *cpu, t_devInstance *dev)
{
    (void)cpu;
    if (dev->ctx) MSM5832_reset((t_MSM5832 *)dev->ctx);
}

// One address holding the digit selected by the low four bits of the port address.
static uint8_t rtcDevRead(t_CPU *cpu, t_devInstance *dev, uint32_t offset)
{
    (void)cpu;
    return (dev->ctx ? MSM5832_read((t_MSM5832 *)dev->ctx, (uint8_t)(offset & 0x0F)) : 0x0F);
}

static void rtcDevWrite(t_CPU *cpu, t_devInstance *dev, uint32_t offset, uint8_t data)
{
    (void)cpu;
    if (dev->ctx) MSM5832_write((t_MSM5832 *)dev->ctx, (uint8_t)(offset & 0x0F), data);
}

static void rtcDevSignal(t_CPU *cpu, t_devInstance *dev, uint8_t pin, bool level)
{
    (void)cpu;
    if (dev->ctx && pin == RTCPIN_HOLD)
        MSM5832_setHold((t_MSM5832 *)dev->ctx, level);
}

// ---- Centronics printer port -----------------------------------------------------------------------
enum { PRNPIN_BUSY = 0, PRNPIN_ACK, PRNPIN_STROBE, PRNPIN_INT, PRNPIN_COUNT };

static const t_devSignalDecl prnSignals[] = {
    { "BUSY",   "Printer busy output",    SIG_OUT, false, 0, false },
    { "ACK",    "Acknowledge output",     SIG_OUT, true,  1, false },
    { "STROBE", "External strobe input",  SIG_IN,  true,  1, false },
    { "INT",    "Interrupt on acknowledge", SIG_OUT, true, 1, true },
};

static uint8_t prnDevInit(t_CPU *cpu, t_devInstance *dev)
{
    cJSON  *j;
    uint8_t mode = CENT_STROBE_AUTO;

    (void)cpu;
    if (g_prnStateUsed >= DEVICE_PRN_MAX)
        return (0);

    // Most designs pulse a strobe; some simply write the data port. Default to the simpler behaviour
    // so a port with no control register still prints.
    j = cJSON_GetObjectItem((cJSON *)dev->json, "strobe");
    if (cJSON_IsString(j) && strcasecmp(j->valuestring, "control") == 0)
        mode = CENT_STROBE_CONTROL;

    dev->ctx = &g_prnState[g_prnStateUsed++];
    Centronics_init((t_Centronics *)dev->ctx, mode, serialIntSlot());

    j = cJSON_GetObjectItem((cJSON *)dev->json, "int");
    ((t_Centronics *)dev->ctx)->intOnAck = (cJSON_IsNumber(j) && j->valueint != 0);
    return (1);
}

static void prnDevReset(t_CPU *cpu, t_devInstance *dev)
{
    (void)cpu;
    if (dev->ctx) Centronics_reset((t_Centronics *)dev->ctx);
}

static uint8_t prnDevRead(t_CPU *cpu, t_devInstance *dev, uint32_t offset)
{
    (void)cpu;
    return (dev->ctx ? Centronics_read((t_Centronics *)dev->ctx, (uint8_t)(offset & 1)) : 0xFF);
}

static void prnDevWrite(t_CPU *cpu, t_devInstance *dev, uint32_t offset, uint8_t data)
{
    (void)cpu;
    if (dev->ctx) Centronics_write((t_Centronics *)dev->ctx, (uint8_t)(offset & 1), data);
}

static void prnDevPoll(t_CPU *cpu, t_devInstance *dev)
{
    t_Centronics *c = (t_Centronics *)dev->ctx;
    (void)cpu;
    if (c == NULL) return;
    Signal_drive(dev->sigBase + PRNPIN_BUSY, !byteRingHasSpace(&c->out));
    Signal_drive(dev->sigBase + PRNPIN_INT,  !(c->intLine && *c->intLine));
}

// ---- Generic latch / port --------------------------------------------------------------------------
// The glue every homebrew design has: a write only latch driving control lines, or a readable port
// sampling them. Nothing shows on real hardware, but internally it wires straight into the netlist,
// and a design can put a Z80 address on it to read or write the register directly.
enum { LATCHPIN_IN0 = 0, LATCHPIN_OUT0 = 8, LATCHPIN_COUNT = 16 };

static const t_devSignalDecl latchSignals[] = {
    { "IN0", "Input bit 0", SIG_IN, false, 0, false }, { "IN1", "Input bit 1", SIG_IN, false, 0, false },
    { "IN2", "Input bit 2", SIG_IN, false, 0, false }, { "IN3", "Input bit 3", SIG_IN, false, 0, false },
    { "IN4", "Input bit 4", SIG_IN, false, 0, false }, { "IN5", "Input bit 5", SIG_IN, false, 0, false },
    { "IN6", "Input bit 6", SIG_IN, false, 0, false }, { "IN7", "Input bit 7", SIG_IN, false, 0, false },
    { "OUT0", "Output bit 0", SIG_OUT, false, 0, false }, { "OUT1", "Output bit 1", SIG_OUT, false, 0, false },
    { "OUT2", "Output bit 2", SIG_OUT, false, 0, false }, { "OUT3", "Output bit 3", SIG_OUT, false, 0, false },
    { "OUT4", "Output bit 4", SIG_OUT, false, 0, false }, { "OUT5", "Output bit 5", SIG_OUT, false, 0, false },
    { "OUT6", "Output bit 6", SIG_OUT, false, 0, false }, { "OUT7", "Output bit 7", SIG_OUT, false, 0, false },
};

// Latched value per instance, so a write only latch can still be read back if the design wants that.
// Per instance: the latched value, and whether a read returns it ("readback":"latch") or samples the
// input pins (the default). Resolved at init: the config tree is not guaranteed to outlive the
// configuration pass (the 6502 path frees it), so nothing reads JSON on an access path.
typedef struct { uint8_t value; uint8_t readbackLatch; } t_latchState;
static t_latchState g_latchValue[DEVICE_MAX];
static int          g_latchUsed = 0;

static uint8_t latchDevInit(t_CPU *cpu, t_devInstance *dev)
{
    (void)cpu;
    if (g_latchUsed >= DEVICE_MAX)
        return (0);
    {
        t_latchState *st = &g_latchValue[g_latchUsed++];
        cJSON        *j  = cJSON_GetObjectItem((cJSON *)dev->json, "readback");

        st->value         = 0;
        st->readbackLatch = (cJSON_IsString(j) && strcasecmp(j->valuestring, "latch") == 0) ? 1 : 0;
        dev->ctx = st;
    }
    return (1);
}

static uint8_t latchDevRead(t_CPU *cpu, t_devInstance *dev, uint32_t offset)
{
    uint8_t v = 0;

    (void)cpu; (void)offset;

    // "readback":"latch" returns what was written; the default samples the input pins.
    if (dev->ctx && ((t_latchState *)dev->ctx)->readbackLatch)
        return (((t_latchState *)dev->ctx)->value);

    for (int i = 0; i < 8; i++)
        if (Signal_level(dev->sigBase + LATCHPIN_IN0 + i))
            v |= (uint8_t)(1u << i);
    return (v);
}

static void latchDevWrite(t_CPU *cpu, t_devInstance *dev, uint32_t offset, uint8_t data)
{
    (void)cpu; (void)offset;
    if (dev->ctx)
        ((t_latchState *)dev->ctx)->value = data;
    for (int i = 0; i < 8; i++)
        Signal_drive(dev->sigBase + LATCHPIN_OUT0 + i, ((data >> i) & 1) != 0);
}

// ---------------------------------------------------------------------------------------------------
// Core 0 USB pump.  Called once per CDC interface from pollUSBtoUART(); shuttles bytes between the
// interface and whichever device owns it.  TinyUSB is only safe to touch from Core 0, which is why
// this is here rather than in the Core 1 device poll.
// ---------------------------------------------------------------------------------------------------
static void devicesUsbPump(int cdcItf)
{
    t_devInstance *dev;
    int            budget = 64;
    uint8_t        b;

    if (cdcItf < 0 || cdcItf >= CFG_TUD_CDC || g_cdcOwner[cdcItf] < 0)
    {
        if (g_prevUsbPump)
            g_prevUsbPump(cdcItf);            // Not ours - let whoever had it before have a go.
        return;
    }

    dev = &g_dev[g_cdcOwner[cdcItf]];
    if (dev->ctx == NULL)
        return;

    if (strcasecmp(dev->name, "MC6850") == 0)
    {
        t_MC6850 *a = (t_MC6850 *)dev->ctx;
        while (budget-- > 0 && MC6850_rxHasSpace(a) && tud_cdc_n_available(cdcItf))
        {
            if (tud_cdc_n_read(cdcItf, &b, 1) != 1) break;
            MC6850_rxPush(a, b);
        }
        while (tud_cdc_n_write_available(cdcItf) > 0 && MC6850_txPop(a, &b))
            tud_cdc_n_write(cdcItf, &b, 1);
        tud_cdc_n_write_flush(cdcItf);
    }
    else if (strcasecmp(dev->name, "I8251") == 0)
    {
        t_I8251 *u = (t_I8251 *)dev->ctx;
        while (budget-- > 0 && I8251_rxHasSpace(u) && tud_cdc_n_available(cdcItf))
        {
            if (tud_cdc_n_read(cdcItf, &b, 1) != 1) break;
            I8251_rxPush(u, b);
        }
        while (tud_cdc_n_write_available(cdcItf) > 0 && I8251_txPop(u, &b))
            tud_cdc_n_write(cdcItf, &b, 1);
        tud_cdc_n_write_flush(cdcItf);
    }
    else if (strcasecmp(dev->name, "Z80DART") == 0)
    {
        t_Z80SIO *sio = (t_Z80SIO *)dev->ctx;
        uint8_t   ch  = (cdcItf == devCdcChannel(dev, VSER_CHANNEL_A) + 1) ? SIO_CH_B : SIO_CH_A;
        while (budget-- > 0 && Z80SIO_rxHasSpace(sio, ch) && tud_cdc_n_available(cdcItf))
        {
            if (tud_cdc_n_read(cdcItf, &b, 1) != 1) break;
            Z80SIO_rxPush(sio, ch, b);
        }
        while (tud_cdc_n_write_available(cdcItf) > 0 && Z80SIO_txPop(sio, ch, &b))
            tud_cdc_n_write(cdcItf, &b, 1);
        tud_cdc_n_write_flush(cdcItf);
    }
    else if (strcasecmp(dev->name, "Centronics") == 0)
    {
        // Output only - a printer has nothing to say back.
        t_Centronics *c = (t_Centronics *)dev->ctx;
        while (tud_cdc_n_write_available(cdcItf) > 0 && Centronics_pop(c, &b))
            tud_cdc_n_write(cdcItf, &b, 1);
        tud_cdc_n_write_flush(cdcItf);
    }
}

#ifdef TARGET_CPU_M6502
// ---------------------------------------------------------------------------------------------------
// 6502 board chips served by the Acorn engines. The MC6854 (Econet ADLC) rides on BBCNet.c's
// Econet-over-AUN engine and the WD1770 / 8271 on BBCFDC.c's controller engine - the same code that
// runs the BBC persona's interfaces, in "device mode": the framework decodes the registers wherever the
// user placed them, the chip's interrupt and request lines are netlist pins, and (for the 1770) the
// drive-control latch becomes pins a Latch device or anything else may drive. Each engine holds one
// instance, so one such device per board, and not alongside the persona's own interface.
// ---------------------------------------------------------------------------------------------------
enum { ADLCPIN_IRQ = 0, ADLCPIN_COUNT };

static const t_devSignalDecl adlcSignals[] = {
    { "IRQ", "Interrupt request (open drain; the BBC takes it to NMI)", SIG_OUT, true, 1, true },
};

static void adlcIrqHook(void *ctx, bool asserted)
{
    t_devInstance *dev = (t_devInstance *)ctx;
    Signal_drive(dev->sigBase + ADLCPIN_IRQ, !asserted);          // active low pin.
}

static uint8_t adlcDevInit(t_CPU *cpu, t_devInstance *dev)
{
    cJSON *j = (cJSON *)dev->json;
    cJSON *js, *jn, *jp, *jc, *sv, *ss, *sn, *hs;

    // The engine holds one instance. A previous DEVICE instance is ours to re-initialise (a config apply
    // without a power cycle re-runs this); the persona's own BBC-NET interface is not.
    if (BBCNet_Enabled() && !BBCNet_DeviceMode())
    {
        debugf("MC6854 '%s': the persona's BBC-NET interface already owns the Econet engine - not instantiated\r\n", dev->id);
        return (0);
    }
    js = cJSON_GetObjectItem(j, "station"); jn = cJSON_GetObjectItem(j, "net");
    jp = cJSON_GetObjectItem(j, "aunport"); jc = cJSON_GetObjectItem(j, "clock");
    BBCNet_SetConfig(1u, cJSON_IsNumber(js) ? (uint8_t)js->valueint : 0u, cJSON_IsNumber(jn) ? (uint8_t)jn->valueint : 0u,
                     cJSON_IsNumber(jp) ? (uint16_t)jp->valueint : 0u, (cJSON_IsNumber(jc) && jc->valueint == 0) ? 0u : 1u);
    sv = cJSON_GetObjectItem(j, "server"); ss = cJSON_GetObjectItem(j, "serverstation"); sn = cJSON_GetObjectItem(j, "servernet");
    if (cJSON_IsString(sv) && sv->valuestring[0])
    {
        uint32_t ip = 0; uint16_t port = 0;
        if (M6502CPU_parseIpPort(sv->valuestring, &ip, &port))
            BBCNet_SetServer(cJSON_IsNumber(ss) ? (uint8_t)ss->valueint : 254u, cJSON_IsNumber(sn) ? (uint8_t)sn->valueint : 0u, ip, port);
    }
    else if (cJSON_IsNumber(ss))
        BBCNet_SetServer((uint8_t)ss->valueint, cJSON_IsNumber(sn) ? (uint8_t)sn->valueint : 0u, 0u, 0u);
    hs = cJSON_GetObjectItem(j, "hosts");
    for (int hi = 0, hn = cJSON_IsArray(hs) ? cJSON_GetArraySize(hs) : 0; hi < hn; hi++)
    {
        cJSON *he = cJSON_GetArrayItem(hs, hi);
        cJSON *hst, *hnt, *hip, *hpt; uint32_t ip = 0; uint16_t port = 0;
        if (!cJSON_IsObject(he)) continue;
        hst = cJSON_GetObjectItem(he, "station"); hnt = cJSON_GetObjectItem(he, "net");
        hip = cJSON_GetObjectItem(he, "ip");      hpt = cJSON_GetObjectItem(he, "port");
        if (cJSON_IsNumber(hst) && cJSON_IsString(hip) && M6502CPU_parseIpPort(hip->valuestring, &ip, &port))
            BBCNet_AddHost((uint8_t)hst->valueint, cJSON_IsNumber(hnt) ? (uint8_t)hnt->valueint : 0u, ip,
                           cJSON_IsNumber(hpt) ? (uint16_t)hpt->valueint : port);
    }
    BBCNet_DeviceAttach(adlcIrqHook, dev);
    BBCNet_Init(cpu);
    dev->ctx = dev;
    return (1);
}

static void    adlcDevReset(t_CPU *cpu, t_devInstance *dev) { (void)dev; BBCNet_HostReset(cpu); }
static uint8_t adlcDevRead (t_CPU *cpu, t_devInstance *dev, uint32_t offset) { (void)dev; return (BBCNet_DeviceAccess(cpu, true, (uint8_t)offset, 0)); }
static void    adlcDevWrite(t_CPU *cpu, t_devInstance *dev, uint32_t offset, uint8_t data) { (void)dev; BBCNet_DeviceAccess(cpu, false, (uint8_t)offset, data); }

// Per slice (~1ms on the board): the engine's fast tick; its reporting poll every ~256 slices, as the
// persona's driver poll would.
static void adlcDevPoll(t_CPU *cpu, t_devInstance *dev)
{
    static uint16_t n = 0;
    (void)dev;
    BBCNet_FastTick(cpu);
    if (((++n) & 0xFF) == 0) BBCNet_Poll(cpu);
}

// ---- WD1770 / Intel 8271 floppy disk controllers -------------------------------------------------
enum { FDPIN_DRIVE = 0, FDPIN_SIDE, FDPIN_DDEN, FDPIN_RESET, FDPIN_INTRQ, FDPIN_DRQ, FDPIN_COUNT };

static const t_devSignalDecl fd1770Signals[] = {
    { "DRIVE", "Drive select (0 = drive 0, 1 = drive 1)",       SIG_IN,  false, 0, false },
    { "SIDE",  "Side select",                                   SIG_IN,  false, 0, false },
    { "DDEN",  "Double density enable (low = MFM, high = FM)",  SIG_IN,  true,  1, false },
    { "RESET", "Master reset",                                  SIG_IN,  true,  1, false },
    { "INTRQ", "Interrupt request (command complete)",          SIG_OUT, false, 0, false },
    { "DRQ",   "Data request (a byte to move)",                 SIG_OUT, false, 0, false },
};

enum { I71PIN_RESET = 0, I71PIN_INT, I71PIN_DRQ, I71PIN_COUNT };

static const t_devSignalDecl fd8271Signals[] = {
    { "RESET", "Reset",                                         SIG_IN,  false, 0, false },
    { "INT",   "Interrupt request (command complete / byte)",   SIG_OUT, false, 0, false },
    { "DRQ",   "Data request (DMA mode; unused by the BBC)",    SIG_OUT, false, 0, false },
};

static void fdLineHook(void *ctx, uint8_t line, bool level)
{
    t_devInstance *dev = (t_devInstance *)ctx;
    bool is1770 = (strcasecmp(dev->name, "WD1770") == 0);
    uint8_t pin = is1770 ? (line == BBCFDC_LINE_INT ? FDPIN_INTRQ : FDPIN_DRQ)
                         : (line == BBCFDC_LINE_INT ? I71PIN_INT  : I71PIN_DRQ);
    Signal_drive(dev->sigBase + pin, level);
}

static uint8_t fdDevInitChip(t_CPU *cpu, t_devInstance *dev, uint8_t chip)
{
    static const struct { const char *name; uint8_t kind; } kinds[] = {
        {"ssd", BBCFDC_KIND_SSD}, {"dsd", BBCFDC_KIND_DSD}, {"mmb", BBCFDC_KIND_MMB}, {"adf", BBCFDC_KIND_ADF},
        {"adl", BBCFDC_KIND_ADL}, {"dds", BBCFDC_KIND_DDS}, {"ddd", BBCFDC_KIND_DDD} };
    cJSON      *j = (cJSON *)dev->json;
    cJSON      *drives = cJSON_GetObjectItem(j, "drives"), *spd = cJSON_GetObjectItem(j, "speed");
    const char *f[4] = {NULL, NULL, NULL, NULL};
    uint8_t     k[4] = {0, 0, 0, 0};

    if (BBCFDC_Enabled() && !BBCFDC_DeviceMode())
    {
        debugf("%s '%s': the persona's BBC-FDC interface already owns the floppy engine - not instantiated\r\n", dev->name, dev->id);
        return (0);
    }
    // "drives": up to four slots - drive 0 side A, drive 0 side B, drive 1 side A, drive 1 side B -
    // each {"file": "<sd path>", "type": "auto|ssd|dsd|mmb|adf|adl|dds|ddd"}, exactly the BBC-FDC
    // interface's param list.
    for (int di = 0; di < 4; di++)
    {
        cJSON *pe = (cJSON_IsArray(drives) && cJSON_GetArraySize(drives) > di) ? cJSON_GetArrayItem(drives, di) : NULL;
        cJSON *pf = cJSON_IsObject(pe) ? cJSON_GetObjectItem(pe, "file") : NULL;
        cJSON *pt = cJSON_IsObject(pe) ? cJSON_GetObjectItem(pe, "type") : NULL;
        cJSON *pn = cJSON_IsObject(pe) ? cJSON_GetObjectItem(pe, "enable") : NULL;
        bool   on = pn == NULL || (cJSON_IsNumber(pn) && pn->valueint == 1) || cJSON_IsTrue(pn);
        f[di] = (on && cJSON_IsString(pf) && pf->valuestring[0]) ? pf->valuestring : NULL;
        if (cJSON_IsString(pt))
            for (unsigned q = 0; q < sizeof(kinds) / sizeof(kinds[0]); q++)
                if (strcasecmp(pt->valuestring, kinds[q].name) == 0) k[di] = kinds[q].kind;
    }
    BBCFDC_SetChip(chip, BBCFDC_BOARD_ACORN);
    BBCFDC_SetConfig(1u, f[0], f[1], f[2], f[3]);
    BBCFDC_SetConfigKinds(k);
    BBCFDC_SetSpeed((cJSON_IsNumber(spd) && spd->valueint != 0) ? 1u : 0u);
    BBCFDC_DeviceAttach(fdLineHook, dev);
    BBCFDC_Init(cpu);
    dev->ctx = dev;
    return (1);
}

static uint8_t fd1770DevInit(t_CPU *cpu, t_devInstance *dev) { return (fdDevInitChip(cpu, dev, BBCFDC_CHIP_1770)); }
static uint8_t fd8271DevInit(t_CPU *cpu, t_devInstance *dev) { return (fdDevInitChip(cpu, dev, BBCFDC_CHIP_8271)); }
static void    fdDevReset(t_CPU *cpu, t_devInstance *dev)    { (void)dev; BBCFDC_HostReset(cpu); }
static uint8_t fdDevRead (t_CPU *cpu, t_devInstance *dev, uint32_t offset) { (void)dev; return (BBCFDC_DeviceAccess(cpu, true, (uint8_t)offset, 0)); }
static void    fdDevWrite(t_CPU *cpu, t_devInstance *dev, uint32_t offset, uint8_t data) { (void)dev; BBCFDC_DeviceAccess(cpu, false, (uint8_t)offset, data); }

// An input pin changed: present the drive-control lines to the engine, as the board latch would.
static void fd1770DevSignal(t_CPU *cpu, t_devInstance *dev, uint8_t pin, bool level)
{
    (void)cpu; (void)pin; (void)level;
    BBCFDC_DeviceSelect(Signal_level(dev->sigBase + FDPIN_DRIVE) ? 1u : 0u,
                        Signal_level(dev->sigBase + FDPIN_SIDE)  ? 1u : 0u,
                        Signal_level(dev->sigBase + FDPIN_DDEN)  ? 0u : 1u,     // /DDEN low = MFM.
                        Signal_level(dev->sigBase + FDPIN_RESET) ? 0u : 1u);    // /RESET active low.
}

static void fd8271DevSignal(t_CPU *cpu, t_devInstance *dev, uint8_t pin, bool level)
{
    (void)cpu; (void)pin; (void)level;
    BBCFDC_DeviceSelect(0u, 0u, 0u, Signal_level(dev->sigBase + I71PIN_RESET) ? 1u : 0u);   // RESET active high on the 8271.
}

static void fdDevPoll(t_CPU *cpu, t_devInstance *dev)
{
    static uint16_t n = 0;
    (void)dev;
    BBCFDC_FastTick(cpu);
    if (((++n) & 0xFF) == 0) BBCFDC_Poll(cpu);
}
#endif  // TARGET_CPU_M6502 (Acorn-engine devices)

#ifdef TARGET_CPU_M6809
// ---------------------------------------------------------------------------------------------------
// WD2797 / WD177x floppy disk controller (pico6809): the chip model drivers/WD177x.c behind the disc
// image media drivers/FDImage.c - the same pair the Dragon persona's DragonDOS interface uses, with the
// board glue (drive select, side, density, motor, READY, /MR in; INTRQ, DRQ out) as pins for the
// interlink, so an experimenter board wires its own latch and interrupts. .vdk / JVC (.dsk) images on
// the SD card, one 768K PSRAM slot per drive from the arena; the web GUI Floppy menu shows and changes
// them. The chip runs in emulated time - the core's bus-cycle counter at the host clock - on the core's
// two device timers, so there is one per board, and none on a Dragon persona (its DRAGONDOS interface
// is this controller already).
// ---------------------------------------------------------------------------------------------------
#include "drivers/WD177x.h"
#include "drivers/FDImage.h"
#include "psramArena.h"

enum { W97PIN_DS0 = 0, W97PIN_DS1, W97PIN_SIDE, W97PIN_DDEN, W97PIN_MOTOR, W97PIN_READY, W97PIN_RESET, W97PIN_INTRQ, W97PIN_DRQ,
       W97PIN_COUNT };

static const t_devSignalDecl wd2797Signals[] = {
    { "DS0",   "Drive select bit 0 (drive = DS1:DS0)",                SIG_IN,  false, 0, false },
    { "DS1",   "Drive select bit 1",                                  SIG_IN,  false, 0, false },
    { "SIDE",  "Side select (WD177x; a WD2797 takes it from the command)", SIG_IN,  false, 0, false },
    { "DDEN",  "Double density enable (low = MFM, high = FM)",         SIG_IN,  true,  0, false },
    { "MOTOR", "Drive motor on (WD279x: the index pulse needs it)",    SIG_IN,  false, 1, false },
    { "READY", "Drive ready (WD279x)",                                 SIG_IN,  false, 1, false },
    { "RESET", "Master reset (/MR)",                                   SIG_IN,  true,  1, false },
    { "INTRQ", "Interrupt request (command complete)",                 SIG_OUT, false, 0, false },
    { "DRQ",   "Data request (a byte to move)",                        SIG_OUT, false, 0, false },
};

#define W97_TICK_CYCLES 64                            // command engine tick while busy.

static struct
{
    t_devInstance *dev;
    t_M6809CPU    *cpu;
    t_WD177x       wd;
    t_WD177xMedia  media;
    t_FDImage      img;
    uint32_t       cycLast;
    uint64_t       usNow;                             // emulated time, from the bus-cycle count.
    uint32_t       usFrac;                            // remainder of that conversion, in cycle*1e6 units.
    bool           timers;                            // the core's device timers are ours (installed after m6809_init).
    uint8_t        resetLevel;
} s_w97;

static inline uint32_t w97Hz(void)
{
    return (s_w97.cpu->hostClkHz ? s_w97.cpu->hostClkHz : 1000000u);
}

static uint64_t __not_in_flash_func(w97NowUs)(void *ctx)
{
    (void) ctx;
    uint32_t c = s_w97.cpu->_M6809.cycles;
    uint64_t t = (uint64_t) (uint32_t) (c - s_w97.cycLast) * 1000000ull + s_w97.usFrac;
    s_w97.cycLast = c;
    s_w97.usNow  += t / w97Hz();
    s_w97.usFrac  = (uint32_t) (t % w97Hz());
    return (s_w97.usNow);
}

static inline uint32_t w97UsToCycles(uint32_t us)
{
    uint32_t c = (uint32_t) (((uint64_t) us * w97Hz() + 999999u) / 1000000u);
    return (c ? c : 1u);
}

// Schedule the engine tick while a command is running (device timer 2).
static void __not_in_flash_func(w97Kick)(void)
{
    t_WD177x *c = &s_w97.wd;
    if (c->phase == WD177X_PH_IDLE && c->indexIntUs == 0)
        return;
    uint32_t cyc = W97_TICK_CYCLES;
    if (!c->armed && !c->waitingMedia && c->phase != WD177X_PH_WRITETRACK)
    {
        uint64_t now = w97NowUs(NULL);
        if (c->busyUntilUs > now)
        {
            uint64_t us = c->busyUntilUs - now;
            cyc = w97UsToCycles(us > 60000u ? 60000u : (uint32_t) us);
        }
    }
    if (cyc > 65535u)
        cyc = 65535u;
    if (s_w97.cpu->_M6809.devDelay2 == 0 || s_w97.cpu->_M6809.devDelay2 > cyc)
        s_w97.cpu->_M6809.devDelay2 = (t_Mc16) cyc;
}

static void __not_in_flash_func(w97TickTimer)(void *context) { (void) context; wd177x_tick(&s_w97.wd); w97Kick(); }
static void __not_in_flash_func(w97FireTimer)(void *context) { (void) context; wd177x_fire(&s_w97.wd); w97Kick(); }

static void __not_in_flash_func(w97Arm)(void *ctx, uint16_t us)
{
    (void) ctx;
    uint32_t cyc = w97UsToCycles(us);
    s_w97.cpu->_M6809.devDelay = (t_Mc16) (cyc > 65535u ? 65535u : cyc);
}

static void __not_in_flash_func(w97SetIntrq)(void *ctx, bool level) { (void) ctx; Signal_drive(s_w97.dev->sigBase + W97PIN_INTRQ, level); }
static void __not_in_flash_func(w97SetDrq)(void *ctx, bool level)   { (void) ctx; Signal_drive(s_w97.dev->sigBase + W97PIN_DRQ, level); }

// m6809_init (the CPU model is applied after the device parse) clears the core's timer callbacks, so they
// are installed at the first reset or register access.
static inline void w97Timers(void)
{
    if (s_w97.timers)
        return;
    s_w97.cpu->_M6809.devTimer  = w97FireTimer;
    s_w97.cpu->_M6809.devTimer2 = w97TickTimer;
    s_w97.timers = true;
}

// The board glue: present the pins to the chip, as the drive latch would.
static void w97ApplyPins(void)
{
    int b = s_w97.dev->sigBase;
    wd177x_setDrive(&s_w97.wd, (uint8_t) ((Signal_level(b + W97PIN_DS0) ? 1u : 0u) | (Signal_level(b + W97PIN_DS1) ? 2u : 0u)));
    wd177x_setSide(&s_w97.wd, Signal_level(b + W97PIN_SIDE) ? 1u : 0u);
    wd177x_setDensity(&s_w97.wd, Signal_level(b + W97PIN_DDEN) ? 0u : 1u);        // /DDEN low = MFM.
    wd177x_setMotor(&s_w97.wd, Signal_level(b + W97PIN_MOTOR) ? 1u : 0u);
    wd177x_setReady(&s_w97.wd, Signal_level(b + W97PIN_READY) ? 1u : 0u);
}

static uint8_t w97DevInit(t_CPU *cpu, t_devInstance *dev)
{
    static const struct { const char *name; uint8_t variant; } chips[] = {
        {"2797", WD177X_2797}, {"1770", WD177X_1770}, {"1772", WD177X_1772}, {"1773", WD177X_1773} };
    cJSON   *j = (cJSON *) dev->json;
    cJSON   *drives = cJSON_GetObjectItem(j, "drives"), *spd = cJSON_GetObjectItem(j, "speed");
    cJSON   *cnt = cJSON_GetObjectItem(j, "count"), *chip = cJSON_GetObjectItem(j, "chip");
    uint8_t  variant = WD177X_2797;
    uint32_t slots[FDIMG_DRIVES];
    int      want = cJSON_IsNumber(cnt) ? cnt->valueint : (cJSON_IsString(cnt) ? atoi(cnt->valuestring) : 2);

    if (s_w97.dev)
    {
        debugf("WD2797 '%s': one floppy controller per board - '%s' has it\r\n", dev->id, s_w97.dev->id);
        return (0);
    }
    for (int d = 0; d < cpu->_drivers.drvCount; d++)
    {
        const char *n = cpu->_drivers.driver[d].name;
        if (n && strncasecmp(n, "Dragon", 6) == 0)
        {
            debugf("WD2797 '%s': not on a Dragon persona - its DRAGONDOS interface is this controller\r\n", dev->id);
            return (0);
        }
    }
    if (cJSON_IsString(chip) || cJSON_IsNumber(chip))
    {
        char cs[8];
        snprintf(cs, sizeof(cs), "%s", cJSON_IsString(chip) ? chip->valuestring : "");
        if (cJSON_IsNumber(chip)) snprintf(cs, sizeof(cs), "%d", chip->valueint);
        for (unsigned q = 0; q < sizeof(chips) / sizeof(chips[0]); q++)
            if (strcmp(cs, chips[q].name) == 0) variant = chips[q].variant;
    }
    if (want < 1) want = 1;
    if (want > FDIMG_DRIVES) want = FDIMG_DRIVES;
    int got = 0;
    for (; got < want; got++)
    {
        slots[got] = PsramArena_Alloc(FDIMG_SLOT_SIZE, "WD2797 disc image");
        if (slots[got] == PSRAM_ARENA_FAIL)
            break;
    }
    if (got == 0)
    {
        debugf("WD2797 '%s': no PSRAM for a disc image (%luK free) - not instantiated\r\n", dev->id, (unsigned long) (PsramArena_Free() / 1024u));
        return (0);
    }
    if (got < want)
        debugf("WD2797 '%s': PSRAM for %d of %d drive(s)\r\n", dev->id, got, want);

    memset(&s_w97, 0, sizeof(s_w97));
    s_w97.dev = dev;
    s_w97.cpu = (t_M6809CPU *) cpu;
    FDImage_Setup(&s_w97.img, cpu, dev->id, (uint8_t) got, slots, &s_w97.wd);
    // "drives": up to four {"file": "<sd path>", "type": "auto" | "ro"} (ro = write-protected).
    for (int d = 0; d < got; d++)
    {
        cJSON *pe = (cJSON_IsArray(drives) && cJSON_GetArraySize(drives) > d) ? cJSON_GetArrayItem(drives, d) : NULL;
        cJSON *pf = cJSON_IsObject(pe) ? cJSON_GetObjectItem(pe, "file") : NULL;
        cJSON *pt = cJSON_IsObject(pe) ? cJSON_GetObjectItem(pe, "type") : NULL;
        cJSON *pn = cJSON_IsObject(pe) ? cJSON_GetObjectItem(pe, "enable") : NULL;
        bool   on = pn == NULL || (cJSON_IsNumber(pn) && pn->valueint == 1) || cJSON_IsTrue(pn);
        if (on && cJSON_IsString(pf) && pf->valuestring[0])
            FDImage_SetFile(&s_w97.img, d, pf->valuestring, cJSON_IsString(pt) && strcasecmp(pt->valuestring, "ro") == 0);
    }
    FDImage_Media(&s_w97.img, &s_w97.media);
    s_w97.media.setIntrq = w97SetIntrq;
    s_w97.media.setDrq   = w97SetDrq;
    s_w97.media.nowUs    = w97NowUs;
    s_w97.media.arm      = w97Arm;
    s_w97.cycLast = s_w97.cpu->_M6809.cycles;
    wd177x_init(&s_w97.wd, &s_w97.media, variant, (cJSON_IsNumber(spd) && spd->valueint == 0) ? 0u : 1u);
    s_w97.resetLevel = 1;
    w97ApplyPins();
    FDImage_Publish(&s_w97.img);
    if (!FDImage_StartMount(&s_w97.img))
        debugf("WD2797 '%s': the inter-core queue is full - the images are not mounted\r\n", dev->id);
    debugf("WD2797 '%s': %s, %d drive(s), %d image(s)\r\n", dev->id,
           variant == WD177X_2797 ? "WD2797" : variant == WD177X_1770 ? "WD1770" : variant == WD177X_1772 ? "WD1772" : "WD1773",
           got, FDImage_Images(&s_w97.img));
    dev->ctx = &s_w97;
    return (1);
}

static void w97DevReset(t_CPU *cpu, t_devInstance *dev)
{
    (void) cpu; (void) dev;
    w97Timers();
    wd177x_reset(&s_w97.wd);
    w97ApplyPins();
}

static uint8_t __not_in_flash_func(w97DevRead)(t_CPU *cpu, t_devInstance *dev, uint32_t offset)
{
    (void) cpu; (void) dev;
    w97Timers();
    uint8_t v = wd177x_read(&s_w97.wd, (uint8_t) (offset & 3));
    w97Kick();
    return (v);
}

static void __not_in_flash_func(w97DevWrite)(t_CPU *cpu, t_devInstance *dev, uint32_t offset, uint8_t data)
{
    (void) cpu; (void) dev;
    w97Timers();
    wd177x_write(&s_w97.wd, (uint8_t) (offset & 3), data);
    w97Kick();
}

static void w97DevSignal(t_CPU *cpu, t_devInstance *dev, uint8_t pin, bool level)
{
    (void) cpu; (void) dev;
    if (pin == W97PIN_RESET)
    {
        if (!level && s_w97.resetLevel)
            wd177x_reset(&s_w97.wd);                  // /MR asserted.
        s_w97.resetLevel = level ? 1 : 0;
    }
    w97ApplyPins();
}

// Core 1 poll: this controller's inter-core responses (anything else stays at the head of the queue for
// its owner), then write-back and the report.
static void w97DevPoll(t_CPU *cpu, t_devInstance *dev)
{
    t_CoreMsg rsp;
    (void) dev;
    while (queue_try_peek(&cpu->responseQueue, &rsp) && FDImage_Response(&s_w97.img, &rsp))
        queue_try_remove(&cpu->responseQueue, &rsp);
    FDImage_Poll(&s_w97.img);
}
#endif  // TARGET_CPU_M6809 (WD2797)

// ---------------------------------------------------------------------------------------------------
// Device catalogue.  The single source of truth for what this firmware can instantiate; the web GUI
// should be served from this rather than carrying its own copy.
// ---------------------------------------------------------------------------------------------------
static const t_DeviceFuncMap deviceFuncMap[] = {
#ifdef TARGET_CPU_Z80
    { "Z80DMA", "Direct Memory Access (DMA)",
      "Moves blocks of data between memory and I/O without the CPU. Can also search for a byte value.",
      DEV_CORE1, DEV_BUS_Z80, dmaSignals, DMAPIN_COUNT,
      dmaDevInit, dmaDevReset, dmaDevRead, dmaDevWrite, dmaDevSignal, NULL,
      dmaIntState, dmaIntAck, dmaIntReti, DMAPIN_IEI, DMAPIN_IEO },
#endif

    { "Z80CTC", "Counter / Timer (CTC)",
      "Four independent timers or event counters. Used for periodic interrupts and to generate baud rates.",
      DEV_CORE0, DEV_BUS_ANY, ctcSignals, CTCPIN_COUNT,
      ctcDevInit, ctcDevReset, ctcDevRead, ctcDevWrite, ctcDevSignal, NULL,
      ctcIntState, ctcIntAck, ctcIntReti, CTCPIN_IEI, CTCPIN_IEO },

    { "Z80PIO", "Parallel Input / Output (PIO)",
      "Two 8 bit ports with handshaking. Used for printers, keyboards and general purpose control lines.",
      DEV_CORE1, DEV_BUS_ANY, pioSignals, PIOPIN_COUNT,
      pioDevInit, pioDevReset, pioDevRead, pioDevWrite, pioDevSignal, NULL,
      pioIntState, pioIntAck, pioIntReti, PIOPIN_IEI, PIOPIN_IEO },

    { "PIT8253", "Interval Timer (8253 / 8254)",
      "Three independent counters with six counting modes. Used for timing, tone generation and interrupts.",
      DEV_CORE0, DEV_BUS_ANY, pitSignals, PITPIN_COUNT,
      pitDevInit, pitDevReset, pitDevRead, pitDevWrite, pitDevSignal, NULL,
      NULL, NULL, NULL, 0xFF, 0xFF },

    { "PPI8255", "Parallel Interface (8255)",
      "Three 8 bit ports (A, B and C) with programmable direction. Port C can also be set a bit at a time.",
      DEV_CORE1, DEV_BUS_ANY, ppiSignals, PPIPIN_COUNT,
      ppiDevInit, ppiDevReset, ppiDevRead, ppiDevWrite, ppiDevSignal, NULL,
      NULL, NULL, NULL, 0xFF, 0xFF },

#ifdef TARGET_CPU_Z80
    { "WD1773", "Floppy Disk Controller (WD1773)",
      "Reads and writes floppy disk images held on the SD card, as the MZ-1E05 and similar cards do.",
      DEV_CORE1, DEV_BUS_Z80, fdcSignals, FDCPIN_COUNT,
      fdcDevInit, fdcDevReset, fdcDevRead, fdcDevWrite, fdcDevSignal, fdcDevPoll,
      NULL, NULL, NULL, 0xFF, 0xFF },
#endif

    { "MC6850", "Serial Port (68B50 ACIA)",
      "Simple asynchronous serial port, the most common serial part in homebrew Z80 designs.",
      DEV_CORE1, DEV_BUS_ANY, aciaSignals, ACIAPIN_COUNT,
      aciaDevInit, aciaDevReset, aciaDevRead, aciaDevWrite, aciaDevSignal, aciaDevPoll,
      NULL, NULL, NULL, 0xFF, 0xFF },

    { "I8251", "Serial Port (8251 USART)",
      "Asynchronous or synchronous serial port, widely used on CP/M and MSX era machines.",
      DEV_CORE1, DEV_BUS_ANY, usartSignals, USARTPIN_COUNT,
      usartDevInit, usartDevReset, usartDevRead, usartDevWrite, usartDevSignal, usartDevPoll,
      NULL, NULL, NULL, 0xFF, 0xFF },

    { "Z80DART", "Dual Serial Port (Z80 DART)",
      "Two asynchronous serial channels with vectored interrupts. The SIO without the synchronous modes.",
      DEV_CORE1, DEV_BUS_ANY, dartSignals, DARTPIN_COUNT,
      dartDevInit, dartDevReset, dartDevRead, dartDevWrite, dartDevSignal, dartDevPoll,
      dartIntState, dartIntAck, dartIntReti, DARTPIN_IEI, DARTPIN_IEO },

    { "MSM5832", "Real Time Clock (MSM5832)",
      "Battery backed clock and calendar. Reads the real date and time once the network has set it.",
      DEV_CORE1, DEV_BUS_ANY, rtcSignals, RTCPIN_COUNT,
      rtcDevInit, rtcDevReset, rtcDevRead, rtcDevWrite, rtcDevSignal, NULL,
      NULL, NULL, NULL, 0xFF, 0xFF },

    { "Centronics", "Printer Port (Centronics)",
      "Parallel printer port. Output appears on a dedicated USB serial channel on the host.",
      DEV_CORE1, DEV_BUS_ANY, prnSignals, PRNPIN_COUNT,
      prnDevInit, prnDevReset, prnDevRead, prnDevWrite, NULL, prnDevPoll,
      NULL, NULL, NULL, 0xFF, 0xFF },

    { "Latch", "Latch / Port (general purpose)",
      "A write drives eight wires, a read samples eight wires. The glue a design uses for banking and control.",
      DEV_CORE1, DEV_BUS_ANY, latchSignals, LATCHPIN_COUNT,
      latchDevInit, NULL, latchDevRead, latchDevWrite, NULL, NULL,
      NULL, NULL, NULL, 0xFF, 0xFF },

#ifdef TARGET_CPU_M6502
    { "MC6854", "Econet (68B54 ADLC over AUN/IP)",
      "Acorn Econet station: the ADLC the network ROMs drive, carried as AUN datagrams to a fileserver on the LAN through the ESP32. One per board.",
      DEV_CORE1, DEV_BUS_6502, adlcSignals, ADLCPIN_COUNT,
      adlcDevInit, adlcDevReset, adlcDevRead, adlcDevWrite, NULL, adlcDevPoll,
      NULL, NULL, NULL, 0xFF, 0xFF },

    { "WD1770", "Floppy Disk Controller (WD1770)",
      "Western Digital 1770 reading and writing DFS and ADFS disc images on the SD card (SSD, DSD, ADF, ADL, MMB). Drive, side, density and reset are pins. One per board.",
      DEV_CORE1, DEV_BUS_6502, fd1770Signals, FDPIN_COUNT,
      fd1770DevInit, fdDevReset, fdDevRead, fdDevWrite, fd1770DevSignal, fdDevPoll,
      NULL, NULL, NULL, 0xFF, 0xFF },

    { "I8271", "Floppy Disk Controller (8271)",
      "Intel 8271 as fitted to the BBC Model B, reading and writing DFS disc images on the SD card (SSD, DSD, MMB). One per board.",
      DEV_CORE1, DEV_BUS_6502, fd8271Signals, I71PIN_COUNT,
      fd8271DevInit, fdDevReset, fdDevRead, fdDevWrite, fd8271DevSignal, fdDevPoll,
      NULL, NULL, NULL, 0xFF, 0xFF },
#endif

#ifdef TARGET_CPU_M6809
    { "WD2797", "Floppy Disk Controller (WD2797 / WD177x)",
      "Western Digital floppy controller reading and writing Dragon / CoCo / OS-9 disc images on the SD card (VDK, JVC/DSK). Drive select, side, density, motor, READY and reset are pins; INTRQ and DRQ go where the board wires them. One per board, 768K PSRAM per drive.",
      DEV_CORE1, DEV_BUS_6809, wd2797Signals, W97PIN_COUNT,
      w97DevInit, w97DevReset, w97DevRead, w97DevWrite, w97DevSignal, w97DevPoll,
      NULL, NULL, NULL, 0xFF, 0xFF },
#endif

    { "SignalPort", "Signal Port (test / bridge)",
      "Maps eight wires onto one address so Z80 code can read and drive them directly.",
      DEV_CORE1, DEV_BUS_ANY, spSignals, SPPIN_COUNT,
      NULL, NULL, spDevRead, spDevWrite, NULL, NULL,
      NULL, NULL, NULL, 0xFF, 0xFF },
};
static const int deviceFuncMapSize = (int)(sizeof(deviceFuncMap) / sizeof(deviceFuncMap[0]));

// ---------------------------------------------------------------------------------------------------
// Signal helpers.
// ---------------------------------------------------------------------------------------------------
static void ilSettleFrom(int handle);

int Signal_count(void)
{
    return (g_sigCount);
}

// Owner id of a signal, whichever kind of owner it has.
static const char *sigOwnerId(int handle)
{
    int devIdx = g_sig[handle].devIdx;

    if (devIdx >= 0)
        return (g_dev[devIdx].id);
    if (devIdx == -1)
        return ("cpu");
    return (g_sigOwner[-devIdx - 2].id);
}

// Register a set of pins for a non-device owner - see the t_sigOwner comment.  Returns the handle of the
// first pin (so the caller can address the rest as base + pin index), or -1 if the tables are full.  The
// declarations must remain valid for the life of the session; a static table in the driver is the norm.
int Signal_registerPins(const char *ownerId, const t_devSignalDecl *decls, int count,
                        t_sigOwnerFunc signalFuncPtr, void *ctx)
{
    int ownerIdx;
    int base = g_sigCount;

    if (ownerId == NULL || decls == NULL || count <= 0)
        return (-1);
    if (g_sigOwnerCount >= SIGNAL_OWNER_MAX || g_sigCount + count > DEVICE_SIGNALS_MAX)
    {
        debugf("Devices: no room to register signals for '%s'\r\n", ownerId);
        return (-1);
    }

    // Re-registration (a persona reload) reuses the same owner slot rather than growing the table.
    for (ownerIdx = 0; ownerIdx < g_sigOwnerCount; ownerIdx++)
        if (strcasecmp(g_sigOwner[ownerIdx].id, ownerId) == 0)
            break;
    if (ownerIdx == g_sigOwnerCount)
    {
        strncpy(g_sigOwner[ownerIdx].id, ownerId, DEVICE_ID_LEN - 1);
        g_sigOwner[ownerIdx].id[DEVICE_ID_LEN - 1] = '\0';
        g_sigOwnerCount++;
    }
    g_sigOwner[ownerIdx].signalFuncPtr = signalFuncPtr;
    g_sigOwner[ownerIdx].ctx           = ctx;

    // Already registered (a second config pass): hand back the existing entries rather than appending a
    // duplicate set, so the owner's cached base handle stays correct.
    for (int i = 0; i < g_sigCount; i++)
    {
        if (g_sig[i].devIdx == (int8_t)(-(ownerIdx + 2)) && g_sig[i].pinIdx == 0)
            return (i);
    }

    for (int pin = 0; pin < count; pin++)
    {
        g_sig[g_sigCount].devIdx      = (int8_t)(-(ownerIdx + 2));
        g_sig[g_sigCount].pinIdx      = (uint8_t)pin;
        g_sig[g_sigCount].decl        = &decls[pin];
        g_sig[g_sigCount].dir         = decls[pin].dir;
        g_sig[g_sigCount].openDrain   = decls[pin].openDrain;
        g_sig[g_sigCount].isOutputNow = (decls[pin].dir == SIG_OUT);
        g_sig[g_sigCount].level       = decls[pin].idleLevel;
        g_sigCount++;
    }
    debugf("Devices: registered %d signal(s) for '%s' (%s.%s ...)\r\n", count, ownerId, ownerId,
           decls[0].name);
    return (base);
}

uint8_t Signal_dirAt(int handle)
{
    if (handle < 0 || handle >= g_sigCount)
        return (SIG_IN);
    return (g_sig[handle].dir);
}

const char *Signal_nameAt(int handle, const char **devIdOut)
{
    if (handle < 0 || handle >= g_sigCount)
        return (NULL);
    if (devIdOut)
        *devIdOut = sigOwnerId(handle);
    return (g_sig[handle].decl->name);
}

int Signal_findPin(t_devInstance *dev, const char *pin)
{
    for (int idx = 0; idx < g_sigCount; idx++)
    {
        if (g_sig[idx].devIdx >= 0 && &g_dev[g_sig[idx].devIdx] == dev &&
            strcasecmp(g_sig[idx].decl->name, pin) == 0)
        {
            return (idx);
        }
    }
    return (-1);
}

// Resolve a "<devid>.<pin>" reference.  "cpu" is the pseudo device.
int Signal_find(const char *ref)
{
    const char *dot;
    char        devId[DEVICE_ID_LEN];
    size_t      len;

    if (ref == NULL)
        return (-1);

    dot = strchr(ref, '.');
    if (dot == NULL)
        return (-1);

    len = (size_t)(dot - ref);
    if (len == 0 || len >= sizeof(devId))
        return (-1);
    memcpy(devId, ref, len);
    devId[len] = '\0';

    for (int idx = 0; idx < g_sigCount; idx++)
    {
        const char *owner = sigOwnerId(idx);
        if (strcasecmp(owner, devId) == 0 && strcasecmp(g_sig[idx].decl->name, dot + 1) == 0)
            return (idx);
    }
    return (-1);
}

bool __not_in_flash_func(Signal_level)(int handle)
{
    if (handle < 0 || handle >= g_sigCount)
        return (false);
    return (g_sig[handle].level);
}

void Signal_setDir(int handle, bool isOutput)
{
    if (handle < 0 || handle >= g_sigCount)
        return;
    if (g_sig[handle].isOutputNow != isOutput)
    {
        g_sig[handle].isOutputNow = isOutput;
        ilSettleFrom(handle);
    }
}

// ---------------------------------------------------------------------------------------------------
// Interlink evaluation.  Push based: setting a source level re-evaluates every node that reads it and
// delivers the result to the destination device, iterating to a fixed point.
// ---------------------------------------------------------------------------------------------------
static bool ilEvalNode(const t_ilNode *n)
{
    bool acc = false;

    for (int idx = 0; idx < n->srcCount; idx++)
    {
        bool v = n->srcConst[idx] ? n->srcConstVal[idx] : Signal_level(n->src[idx]);
        if (n->srcInvert[idx])
            v = !v;

        if (idx == 0)
        {
            acc = v;
            continue;
        }

        switch (n->op)
        {
        case IL_AND:  case IL_NAND: acc = acc && v; break;
        case IL_OR:   case IL_NOR:  acc = acc || v; break;
        case IL_XOR:  case IL_XNOR: acc = (acc != v); break;
        default:                    acc = acc || v; break;   // BUF/NOT with >1 term: treat as OR.
        }
    }

    switch (n->op)
    {
    case IL_NOT: case IL_NAND: case IL_NOR: case IL_XNOR: return (!acc);
    default:                                              return (acc);
    }
}

// Deliver a level to a destination pin and notify its owning device.
static void ilDeliver(int handle, bool level)
{
    t_signal *s = &g_sig[handle];

    if (s->level == level)
        return;
    s->level = level;

    if (s->devIdx >= 0)
    {
        const t_DeviceFuncMap *type = &deviceFuncMap[g_dev[s->devIdx].typeIdx];
        if (type->signalFuncPtr && (s->dir == SIG_IN || (s->dir == SIG_BIDIR && !s->isOutputNow)))
            type->signalFuncPtr(g_cpu, &g_dev[s->devIdx], s->pinIdx, level);
    }
    else if (s->devIdx <= -2)
    {
        // A driver-owned pin (see t_sigOwner).  Only inputs are delivered; its outputs are driven BY it.
        t_sigOwner *owner = &g_sigOwner[-s->devIdx - 2];
        if (owner->signalFuncPtr && (s->dir == SIG_IN || (s->dir == SIG_BIDIR && !s->isOutputNow)))
            owner->signalFuncPtr(owner->ctx, s->pinIdx, level);
    }
    else
    {
#ifdef TARGET_CPU_M6502
        // cpu.* destinations. /IRQ is a level the core ORs with the physical line on every instruction;
        // /NMI is taken on its falling edge, exactly as the pin.
        if (s->pinIdx == CPUPIN_IRQ)
            g_m6502DevIrq = (uint8_t) (level ? 0 : 1);
        else if (s->pinIdx == CPUPIN_NMI && !level && g_cpu != NULL)
            g_cpu->_M6502.nmiEdge = 1;
#elif defined(TARGET_CPU_M6809)
        // cpu.* destinations: each active-low input sets or clears its bit in the device framework's
        // soft-line byte, which the core samples live at every instruction boundary.
        {
            uint8_t bit = (s->pinIdx == CPUPIN_IRQ)  ? M6809_LINE_IRQ  :
                          (s->pinIdx == CPUPIN_FIRQ) ? M6809_LINE_FIRQ :
                          (s->pinIdx == CPUPIN_NMI)  ? M6809_LINE_NMI  :
                          (s->pinIdx == CPUPIN_HALT) ? M6809_LINE_HALT : 0;
            if (bit)
                g_m6809DevLines = (uint8_t) (level ? (g_m6809DevLines & ~bit) : (g_m6809DevLines | bit));
        }
#else
        // cpu.* destinations.  INT routes to the software interrupt hook already used for virtual
        // devices participating in the IM2 sequence.
        if (s->pinIdx == CPUPIN_INT && g_cpu != NULL)
            g_cpu->swIntAssert = !level;     // /INT is active low.
#endif
    }
}

// Re-evaluate every node fed by 'handle', then anything those changes feed, to a fixed point.
static void ilSettleFrom(int handle)
{
    int changed = 1;
    int guard   = 0;

    if (g_nodeCount == 0)
        return;

    while (changed && guard++ < INTERLINK_MAX_SETTLE)
    {
        changed = 0;
        for (int n = 0; n < g_nodeCount; n++)
        {
            bool level;
            if (!g_node[n].enable || g_node[n].dst < 0)
                continue;

            level = ilEvalNode(&g_node[n]);
            if (g_sig[g_node[n].dst].level != level)
            {
                ilDeliver(g_node[n].dst, level);
                changed = 1;
            }
        }
    }

    if (guard >= INTERLINK_MAX_SETTLE && !g_settleWarned)
    {
        g_settleWarned = true;
        debugf("Interlink: net did not settle in %d iterations - check for a feedback loop\r\n",
               INTERLINK_MAX_SETTLE);
    }
    (void)handle;
}

void __not_in_flash_func(Signal_drive)(int handle, bool level)
{
    if (handle < 0 || handle >= g_sigCount)
        return;

    if (g_sig[handle].level == level)
        return;

    g_sig[handle].level = level;
    ilSettleFrom(handle);
}

#ifdef TARGET_CPU_Z80
// ---------------------------------------------------------------------------------------------------
// Z80DMA device binding.  The chip model reaches the bus only through this table.
// ---------------------------------------------------------------------------------------------------
static uint8_t dmaBusReadMem(void *ctx, uint16_t addr)
{
    (void)ctx;
    return (Z80CPU_readByte(g_cpu, addr));
}

static void dmaBusWriteMem(void *ctx, uint16_t addr, uint8_t data)
{
    (void)ctx;
    Z80CPU_writeByte(g_cpu, addr, data);
}

static uint8_t dmaBusReadIO(void *ctx, uint16_t addr)
{
    (void)ctx;
    return (Z80CPU_readIO(g_cpu, addr));
}

static void dmaBusWriteIO(void *ctx, uint16_t addr, uint8_t data)
{
    (void)ctx;
    Z80CPU_writeIO(g_cpu, addr, data);
}

static void dmaBusAcquire(void *ctx)
{
    t_devInstance *dev = (t_devInstance *)ctx;

    // Assert /BUSACK so the host sees a bus acknowledge exactly as it would with a real DMA on the bus.
    if (dev->busack)
        Z80CPU_setBusAck(true);

    // The Z8410 asserts /BUSREQ and waits for /BAI; model the pins so anything wired sees it.
    Signal_drive(dev->sigBase + DMAPIN_BUSREQ, false);

    // Acquisition overhead: 1 T-state RDY->BUSREQ plus 2 for BAI stable.
    if (g_cpu)
        g_cpu->_Z80.cycles += 3;
}

static void dmaBusRelease(void *ctx, bool byteMode)
{
    t_devInstance *dev = (t_devInstance *)ctx;

    Signal_drive(dev->sigBase + DMAPIN_BUSREQ, true);

    if (dev->busack)
        Z80CPU_setBusAck(false);

    if (g_cpu)
        g_cpu->_Z80.cycles += byteMode ? 1 : 2;
}

static bool dmaBusHostRequested(void *ctx)
{
    (void)ctx;
    return (Z80CPU_hostBusRequested());
}

static void dmaBusAddCycles(void *ctx, int tStates)
{
    (void)ctx;
    if (g_cpu)
        g_cpu->_Z80.cycles += (uint32_t)tStates;
}

static void dmaBusIntChanged(void *ctx, bool asserted, uint8_t vector)
{
    t_devInstance *dev = (t_devInstance *)ctx;

    // /INT is active low.
    Signal_drive(dev->sigBase + DMAPIN_INT, !asserted);
    devicesUpdateDaisy();
    (void)vector;
}

static const t_dmaBus dmaBusOps = {
    dmaBusReadMem, dmaBusWriteMem, dmaBusReadIO, dmaBusWriteIO,
    dmaBusAcquire, dmaBusRelease, dmaBusHostRequested, dmaBusAddCycles, dmaBusIntChanged
};

static uint8_t dmaDevInit(t_CPU *cpu, t_devInstance *dev)
{
    t_Z80DMA *dma;

    if (g_dmaStateUsed >= DEVICE_MAX)
        return (0);

    dma      = &g_dmaState[g_dmaStateUsed++];
    dev->ctx = dma;

    Z80DMA_init(dma, &dmaBusOps, dev);
    dma->maxBurst = dev->maxBurst;

    return (1);
}

static void dmaDevReset(t_CPU *cpu, t_devInstance *dev)
{
    if (dev->ctx)
        Z80DMA_reset((t_Z80DMA *)dev->ctx);
}

static uint8_t dmaDevRead(t_CPU *cpu, t_devInstance *dev, uint32_t offset)
{
    return (dev->ctx ? Z80DMA_read((t_Z80DMA *)dev->ctx) : 0xFF);
}

static void dmaDevWrite(t_CPU *cpu, t_devInstance *dev, uint32_t offset, uint8_t data)
{
    if (dev->ctx)
        Z80DMA_write((t_Z80DMA *)dev->ctx, data);
}

static void dmaDevSignal(t_CPU *cpu, t_devInstance *dev, uint8_t pin, bool level)
{
    t_Z80DMA *dma = (t_Z80DMA *)dev->ctx;

    if (dma == NULL)
        return;

    if (pin == DMAPIN_RDY)
        Z80DMA_setReady(dma, level);
}

#endif  // TARGET_CPU_Z80 (Z80DMA bus)
#if defined(TARGET_CPU_M6502) || defined(TARGET_CPU_M6809)
// 6502 and 6809: a device lives in memory space. The core's map is 512-byte blocks; a block a device touches is
// split into per-address pointers (each keeping the block's own type and base, which is what the read
// path expects: it adds the in-block offset itself) and the device's addresses become FUNC entries.
static uint8_t *devDispatch(t_CPU *cpu, bool read, uint16_t addr, uint8_t data);
static void m6502InstallFunc(t_CPU *cpu, uint16_t addr, t_MemoryFunc fn)
{
    uint32_t blk  = addr / MEMORY_BLOCK_SIZE;
    uint32_t ent  = cpu->_SRAM.membankPtr[blk];
    uint32_t base = blk * MEMORY_BLOCK_SIZE;

    if ((ent >> 24) != MEMBANK_TYPE_PTR)
    {
        for (uint32_t a = base; a < base + MEMORY_BLOCK_SIZE; a++)
            cpu->_PSRAM->memPtr[a] = ent;
        cpu->_SRAM.membankPtr[blk] = (MEMBANK_TYPE_PTR << 24) | base;
    }
    cpu->_PSRAM->memPtr[addr]   = (MEMBANK_TYPE_FUNC << 24) | addr;
#ifdef TARGET_CPU_M6809
    M6809_SET_MEMIO(cpu, addr, fn);
#else
    M6502_SET_MEMIO(cpu, addr, fn);
#endif
}
#endif

// ---------------------------------------------------------------------------------------------------
// Address decode dispatch.  Installed into ioPtr[]/memioPtr[], so a device costs the Z80 hot path
// nothing beyond the pointer test which is already there.
// ---------------------------------------------------------------------------------------------------
// ---- Device I/O trace ring (see devices.h).  Recorded inline, never printed from here. ------------
static t_devTraceEntry g_trace[DEVICE_TRACE_MAX];
static volatile bool   g_traceOn    = false;
static uint32_t        g_traceWrite = 0;     // Total recorded; index = g_traceWrite % DEVICE_TRACE_MAX.

static inline void __not_in_flash_func(devTraceRecord)(uint16_t addr, uint8_t value, bool read,
                                                       bool claimed, int devIdx)
{
    t_devTraceEntry *e;

    if (!g_traceOn)
        return;
    e = &g_trace[g_traceWrite % DEVICE_TRACE_MAX];
    e->addr    = addr;
    e->value   = value;
    e->isRead  = read ? 1 : 0;
    e->claimed = claimed ? 1 : 0;
    e->devIdx  = (int8_t)devIdx;
    g_traceWrite++;
}

void devicesTraceEnable(bool on)  { g_traceOn = on; }
bool devicesTraceEnabled(void)    { return (g_traceOn); }
void devicesTraceClear(void)      { g_traceWrite = 0; }

int devicesTraceCount(void)
{
    return ((int)(g_traceWrite < DEVICE_TRACE_MAX ? g_traceWrite : DEVICE_TRACE_MAX));
}

// Index 0 is the oldest entry still held, so a dump reads in the order the accesses happened.
const t_devTraceEntry *devicesTraceAt(int idx)
{
    int held = devicesTraceCount();

    if (idx < 0 || idx >= held)
        return (NULL);
    if (g_traceWrite < DEVICE_TRACE_MAX)
        return (&g_trace[idx]);
    return (&g_trace[(g_traceWrite + idx) % DEVICE_TRACE_MAX]);
}

static uint8_t *__not_in_flash_func(devDispatch)(t_CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    for (int idx = 0; idx < g_devCount; idx++)
    {
        t_devInstance *dev = &g_dev[idx];
        uint32_t       off;

        uint32_t       dec;

        if (!dev->enable)
            continue;

        // A Z80 I/O device decodes A0-A7 only.  A8-A15 carry whatever the CPU happened to put there:
        // the accumulator for OUT (n),A / IN A,(n), or B for OUT (C),r.  So a device declared at an
        // 8-bit port must answer on any page, exactly as the real chip does - matching the full 16-bit
        // address would make it respond only while A (or B) happened to be zero.  A device deliberately
        // placed above 0xFF (the X1's 0FF8-0FFF FDC, for one) keeps full 16-bit decoding.
        dec = (dev->isIO && dev->addr < 0x100) ? (uint32_t)(addr & 0xFF) : (uint32_t)addr;

        if (dec < dev->addr)
            continue;

        off = dec - dev->addr;
        if (dev->mirror)
            off %= dev->mirror;
        if (off >= dev->size)
            continue;

        {
            const t_DeviceFuncMap *type = &deviceFuncMap[dev->typeIdx];
            if (read)
            {
                uint8_t v = type->readFuncPtr ? type->readFuncPtr(cpu, dev, off) : 0xFF;
                devTraceRecord(addr, v, true, true, idx);
                return ((uint8_t *)(uintptr_t)v);
            }

            if (type->writeFuncPtr)
                type->writeFuncPtr(cpu, dev, off, data);
            devTraceRecord(addr, data, false, true, idx);
            return ((uint8_t *)(uintptr_t)1);
        }
    }

    devTraceRecord(addr, read ? 0xFF : data, read, false, -1);
    return ((uint8_t *)(uintptr_t)(read ? 0xFF : 1));
}

// ---------------------------------------------------------------------------------------------------
// Configuration.
// ---------------------------------------------------------------------------------------------------
static int devFindType(const char *name)
{
    for (int idx = 0; idx < deviceFuncMapSize; idx++)
    {
        if (strcasecmp(deviceFuncMap[idx].devName, name) == 0)
            return (idx);
    }
    return (-1);
}

static uint8_t ilParseOp(const char *op, uint8_t srcCount)
{
    if (op == NULL)
        return (srcCount > 1 ? IL_OR : IL_BUF);

    if (strcasecmp(op, "BUF")  == 0) return (IL_BUF);
    if (strcasecmp(op, "NOT")  == 0) return (IL_NOT);
    if (strcasecmp(op, "AND")  == 0) return (IL_AND);
    if (strcasecmp(op, "OR")   == 0) return (IL_OR);
    if (strcasecmp(op, "NAND") == 0) return (IL_NAND);
    if (strcasecmp(op, "NOR")  == 0) return (IL_NOR);
    if (strcasecmp(op, "XOR")  == 0) return (IL_XOR);
    if (strcasecmp(op, "XNOR") == 0) return (IL_XNOR);

    debugf("Interlink: unknown operator '%s', defaulting to OR\r\n", op);
    return (IL_OR);
}

// Register one instance's declared pins in the global signal table.
static void devRegisterSignals(int devIdx)
{
    const t_DeviceFuncMap *type = &deviceFuncMap[g_dev[devIdx].typeIdx];

    g_dev[devIdx].sigBase = g_sigCount;

    for (uint8_t pin = 0; pin < type->signalCount; pin++)
    {
        if (g_sigCount >= DEVICE_SIGNALS_MAX)
        {
            debugf("Devices: signal table full, '%s' pins truncated\r\n", g_dev[devIdx].id);
            return;
        }

        g_sig[g_sigCount].devIdx      = (int8_t)devIdx;
        g_sig[g_sigCount].pinIdx      = pin;
        g_sig[g_sigCount].decl        = &type->signals[pin];
        g_sig[g_sigCount].dir         = type->signals[pin].dir;
        g_sig[g_sigCount].openDrain   = type->signals[pin].openDrain;
        g_sig[g_sigCount].isOutputNow = (type->signals[pin].dir == SIG_OUT);
        g_sig[g_sigCount].level       = type->signals[pin].idleLevel;
        g_sigCount++;
    }
}

static void devRegisterCpuSignals(void)
{
    for (uint8_t pin = 0; pin < CPUPIN_COUNT && g_sigCount < DEVICE_SIGNALS_MAX; pin++)
    {
        g_sig[g_sigCount].devIdx      = -1;
        g_sig[g_sigCount].pinIdx      = pin;
        g_sig[g_sigCount].decl        = &cpuSignals[pin];
        g_sig[g_sigCount].dir         = cpuSignals[pin].dir;
        g_sig[g_sigCount].openDrain   = cpuSignals[pin].openDrain;
        g_sig[g_sigCount].isOutputNow = (cpuSignals[pin].dir == SIG_OUT);
        g_sig[g_sigCount].level       = cpuSignals[pin].idleLevel;
        g_sigCount++;
    }
}

// ---------------------------------------------------------------------------------------------------
// Built-in devices declared by a driver (see devices.h).  They are injected into the configuration tree
// as ordinary entries rather than instantiated down a parallel path: one instantiation path means one
// set of range checks, one set of error messages, and no second implementation to drift out of step.
// ---------------------------------------------------------------------------------------------------
typedef struct {
    char     type[24];                  // Catalogue name, e.g. "Z80DMA".
    char     id[DEVICE_ID_LEN];
    uint32_t addr;
    uint32_t size;
    uint32_t maxBurst;
    bool     isIO;
    bool     busack;
} t_devBuiltin;

typedef struct {
    char dst[24];                       // "fddma.RDY"
    char src[24];                       // "x1fdc.DRQ", or a literal "1"/"0".
} t_devBuiltinLink;

static t_devBuiltin     g_builtin[DEVICE_BUILTIN_MAX];
static int              g_builtinCount = 0;
static t_devBuiltinLink g_builtinLink[DEVICE_BUILTIN_LINKS];
static int              g_builtinLinkCount = 0;

bool devicesRequestBuiltin(const char *typeName, const char *id, uint32_t addr, uint32_t size,
                           bool isIO, bool busack, uint32_t maxBurst)
{
    t_devBuiltin *b;

    if (typeName == NULL || id == NULL || g_builtinCount >= DEVICE_BUILTIN_MAX)
        return (false);

    b = &g_builtin[g_builtinCount++];
    strncpy(b->type, typeName, sizeof(b->type) - 1);
    b->type[sizeof(b->type) - 1] = '\0';
    strncpy(b->id, id, DEVICE_ID_LEN - 1);
    b->id[DEVICE_ID_LEN - 1] = '\0';
    b->addr     = addr;
    b->size     = size;
    b->isIO     = isIO;
    b->busack   = busack;
    b->maxBurst = maxBurst;
    return (true);
}

bool devicesRequestLink(const char *dstPin, const char *srcPin)
{
    t_devBuiltinLink *l;

    if (dstPin == NULL || srcPin == NULL || g_builtinLinkCount >= DEVICE_BUILTIN_LINKS)
        return (false);

    l = &g_builtinLink[g_builtinLinkCount++];
    strncpy(l->dst, dstPin, sizeof(l->dst) - 1);
    l->dst[sizeof(l->dst) - 1] = '\0';
    strncpy(l->src, srcPin, sizeof(l->src) - 1);
    l->src[sizeof(l->src) - 1] = '\0';
    return (true);
}

// Add the declared built-ins to the config tree, unless the user has already configured the same device
// or driven the same pin.  Items are added to the caller's cJSON tree and freed with it.
static void devicesInjectBuiltins(cJSON *z80_obj)
{
    cJSON *devArr;
    cJSON *ilArr;

    if (g_builtinCount == 0 && g_builtinLinkCount == 0)
        return;

    devArr = cJSON_GetObjectItem(z80_obj, "device");
    if (!cJSON_IsArray(devArr))
        devArr = cJSON_GetObjectItem(z80_obj, "devices");
    if (!cJSON_IsArray(devArr))
    {
        cJSON_DeleteItemFromObject(z80_obj, "device");      // Present but not an array - replace it.
        devArr = cJSON_CreateArray();
        if (devArr == NULL)
            return;
        cJSON_AddItemToObject(z80_obj, "device", devArr);
    }

    for (int i = 0; i < g_builtinCount; i++)
    {
        const t_devBuiltin *b = &g_builtin[i];
        bool                taken = false;
        cJSON              *d;

        for (int j = 0; j < cJSON_GetArraySize(devArr) && !taken; j++)
        {
            cJSON *item = cJSON_GetArrayItem(devArr, j);
            cJSON *jen  = cJSON_GetObjectItem(item, "enable");
            cJSON *jid  = cJSON_GetObjectItem(item, "id");
            cJSON *jadr = cJSON_GetObjectItem(item, "addr");

            // A DISABLED entry is not a device.  The instantiation loop below skips it, so treating it as
            // an override leaves the machine with no DMA at all - which is exactly what happens when the
            // user unticks the device in the GUI expecting the built-in to take over.
            if (cJSON_IsNumber(jen) && jen->valueint != 1)
                continue;

            if (cJSON_IsString(jid) && strcasecmp(jid->valuestring, b->id) == 0)
                taken = true;
            else if (cJSON_IsNumber(jadr) && (uint32_t)jadr->valuedouble == b->addr)
                taken = true;
        }
        if (taken)
        {
            debugf("Devices: built-in '%s' already in the config, using the configured one\r\n", b->id);
            continue;
        }

        d = cJSON_CreateObject();
        if (d == NULL)
            continue;
        cJSON_AddStringToObject(d, "name", b->type);
        cJSON_AddStringToObject(d, "id",   b->id);
        cJSON_AddNumberToObject(d, "enable", 1);
        cJSON_AddStringToObject(d, "type", b->isIO ? "IO" : "MEMORY");
        cJSON_AddNumberToObject(d, "addr", (double)b->addr);
        cJSON_AddNumberToObject(d, "size", (double)b->size);
        cJSON_AddNumberToObject(d, "busack", b->busack ? 1 : 0);
        cJSON_AddNumberToObject(d, "maxburst", (double)b->maxBurst);
        cJSON_AddItemToArray(devArr, d);
        debugf("Devices: built-in %s '%s' at %s 0x%04lX\r\n", b->type, b->id,
               b->isIO ? "IO" : "MEM", (unsigned long)b->addr);
    }

    if (g_builtinLinkCount == 0)
        return;

    ilArr = cJSON_GetObjectItem(z80_obj, "interlink");
    if (!cJSON_IsArray(ilArr))
    {
        cJSON_DeleteItemFromObject(z80_obj, "interlink");
        ilArr = cJSON_CreateArray();
        if (ilArr == NULL)
            return;
        cJSON_AddItemToObject(z80_obj, "interlink", ilArr);
    }

    for (int i = 0; i < g_builtinLinkCount; i++)
    {
        const t_devBuiltinLink *l = &g_builtinLink[i];
        bool                    taken = false;
        cJSON                  *node, *srcArr;

        for (int j = 0; j < cJSON_GetArraySize(ilArr) && !taken; j++)
        {
            cJSON *node = cJSON_GetArrayItem(ilArr, j);
            cJSON *jen  = cJSON_GetObjectItem(node, "enable");
            cJSON *jdst = cJSON_GetObjectItem(node, "dst");

            if (cJSON_IsNumber(jen) && jen->valueint != 1)
                continue;                       // Disabled node drives nothing - see above.
            if (cJSON_IsString(jdst) && strcasecmp(jdst->valuestring, l->dst) == 0)
                taken = true;
        }
        if (taken)
        {
            debugf("Devices: '%s' already driven by the config, leaving it alone\r\n", l->dst);
            continue;
        }

        node   = cJSON_CreateObject();
        srcArr = cJSON_CreateArray();
        if (node == NULL || srcArr == NULL)
        {
            cJSON_Delete(node);
            cJSON_Delete(srcArr);
            continue;
        }
        cJSON_AddStringToObject(node, "dst", l->dst);
        cJSON_AddItemToArray(srcArr, cJSON_CreateString(l->src));
        cJSON_AddItemToObject(node, "src", srcArr);
        cJSON_AddItemToArray(ilArr, node);
    }
}

bool devicesConfigFromJSON(t_CPU *cpu, cJSON *z80_obj)
{
    cJSON *devArr;
    cJSON *ilArr;

    g_cpu          = cpu;
    g_devCount     = 0;
    g_tickCount    = 0;
    g_nodeCount    = 0;
#ifdef TARGET_CPU_Z80
    g_dmaStateUsed = 0;
#endif

    // Keep the pins DRIVERS registered.  Driver init runs BEFORE this (deliberately - the interlink has to
    // be able to resolve "x1fdc.DRQ"), and a driver only ever initialises once, so clearing the whole
    // signal table here would drop those pins for good AND leave the driver driving a handle that now
    // belongs to some device's input.  Compact them to the front, in order, so the base handle each driver
    // cached stays valid, and let the cpu and device pins be appended after them as before.
    {
        int keep = 0;
        for (int i = 0; i < g_sigCount; i++)
        {
            if (g_sig[i].devIdx > -2)
                continue;                       // A device or cpu pin - re-registered below.
            if (i != keep)
                g_sig[keep] = g_sig[i];
            keep++;
        }
        g_sigCount = keep;
    }

    // Every per-type instance pool must be rewound too, not just the DMA's.  Only one partition is ever
    // instantiated, so today this runs once per boot - but a second configuration pass (a partition
    // switch, or a config apply without a power cycle) would otherwise hand out slots from where the
    // last pass left off, silently refuse devices once a pool filled, and leak the floppy buffer.
    g_ctcStateUsed = 0;
    g_pioStateUsed = 0;
    g_pitStateUsed = 0;
    g_ppiStateUsed = 0;
    g_daisyCount   = 0;
    g_aciaStateUsed = 0;
    g_usartStateUsed = 0;
    g_rtcStateUsed = 0;
    g_prnStateUsed = 0;
    g_dartStateUsed = 0;
    g_serialIntUsed = 0;
    g_latchUsed    = 0;
    for (int i = 0; i < CFG_TUD_CDC; i++)
        g_cdcOwner[i] = -1;

#ifdef TARGET_CPU_Z80
    if (g_fdcBuf != NULL)
    {
        free(g_fdcBuf);
        g_fdcBuf = NULL;
    }
    for (int fd = 0; fd < FDC_MAX_DRIVES; fd++)
    {
        if (g_fdcName[fd] != NULL)
        {
            free(g_fdcName[fd]);
            g_fdcName[fd] = NULL;
        }
    }
    g_fdcUsed   = false;
    g_fdcDrives = 0;
#endif
    g_settleWarned = false;
    memset(g_fanoutCount, 0, sizeof(g_fanoutCount));

    // Drivers declare their machine's own hardware before this runs; fold it in so the rest of the
    // function cannot tell a built-in from a configured device.
    devicesInjectBuiltins(z80_obj);

    // Canonical key is "device"; "devices" is accepted as an alias.
    devArr = cJSON_GetObjectItem(z80_obj, "device");
    if (!cJSON_IsArray(devArr))
        devArr = cJSON_GetObjectItem(z80_obj, "devices");
    if (!cJSON_IsArray(devArr))
    {
        // Say so rather than returning in silence.  "No devices configured" from dbgsh cannot distinguish
        // a config that has no device array from one whose array never reached the firmware - and the
        // config the firmware reads is the JSON stored in FLASH, not the file on the SD card.
        debugf("Devices: no \"device\" array in the stored config for this partition\r\n");
        return (true);
    }

    // ---- Instantiate. --------------------------------------------------------------------------------
    {
        int count = cJSON_GetArraySize(devArr);
        debugf("Devices: configuring %d entr%s\r\n", count, count == 1 ? "y" : "ies");
        for (int idx = 0; idx < count && g_devCount < DEVICE_MAX; idx++)
        {
            cJSON *item = cJSON_GetArrayItem(devArr, idx);
            cJSON *jname, *jenable, *jid, *jtype, *jaddr, *jsize;
            int    typeIdx;

            if (!cJSON_IsObject(item))
                continue;

            jenable = cJSON_GetObjectItem(item, "enable");
            if (cJSON_IsNumber(jenable) && jenable->valueint != 1)
                continue;

            jname = cJSON_GetObjectItem(item, "name");
            if (!cJSON_IsString(jname))
                continue;

            typeIdx = devFindType(jname->valuestring);
            if (typeIdx < 0)
            {
                debugf("Devices: unknown device '%s', skipping\r\n", jname->valuestring);
                continue;
            }

            jaddr = cJSON_GetObjectItem(item, "addr");
            jsize = cJSON_GetObjectItem(item, "size");
            if (!cJSON_IsNumber(jaddr))
            {
                debugf("Devices: '%s' has no addr, skipping\r\n", jname->valuestring);
                continue;
            }

            {
                t_devInstance *dev = &g_dev[g_devCount];
                cJSON         *j;

                memset(dev, 0, sizeof(t_devInstance));
                dev->name    = deviceFuncMap[typeIdx].devName;
                dev->typeIdx = typeIdx;
                dev->enable  = true;
                dev->addr    = (uint32_t)jaddr->valuedouble;
                dev->size    = cJSON_IsNumber(jsize) ? (uint32_t)jsize->valuedouble : 1;

                jid = cJSON_GetObjectItem(item, "id");
                if (cJSON_IsString(jid))
                    strncpy(dev->id, jid->valuestring, DEVICE_ID_LEN - 1);
                else
                    snprintf(dev->id, DEVICE_ID_LEN, "dev%d", g_devCount);

                jtype = cJSON_GetObjectItem(item, "type");
                dev->isIO = !(cJSON_IsString(jtype) && strcasecmp(jtype->valuestring, "MEMORY") == 0);

                j = cJSON_GetObjectItem(item, "mirror");
                dev->mirror = cJSON_IsNumber(j) ? (uint32_t)j->valuedouble : 0;
                j = cJSON_GetObjectItem(item, "busack");
                dev->busack = cJSON_IsNumber(j) ? (j->valueint != 0) : true;
                j = cJSON_GetObjectItem(item, "maxburst");
                dev->maxBurst = cJSON_IsNumber(j) ? (uint32_t)j->valuedouble : 4096;
                j = cJSON_GetObjectItem(item, "refresh");
                dev->refreshEvery = cJSON_IsNumber(j) ? (uint32_t)j->valuedouble : 0;
                j = cJSON_GetObjectItem(item, "trace");
                dev->trace = cJSON_IsNumber(j) ? (j->valueint != 0) : false;

                if (dev->addr + dev->size > (dev->isIO ? IO_PAGE_SIZE : MEMORY_PAGE_SIZE))
                {
                    debugf("Devices: '%s' decode 0x%04lX+%lu out of range, skipping\r\n",
                           dev->id, (unsigned long)dev->addr, (unsigned long)dev->size);
                    continue;
                }

                dev->json = item;
                devRegisterSignals(g_devCount);

                if (deviceFuncMap[typeIdx].initFuncPtr &&
                    deviceFuncMap[typeIdx].initFuncPtr(cpu, dev) == 0)
                {
                    debugf("Devices: '%s' init failed, skipping\r\n", dev->id);
                    g_sigCount = dev->sigBase;
                    continue;
                }

                // Install the decode.  Devices are applied after the memory and IO maps so a device's
                // decode is authoritative over a blanket region.
                for (uint32_t a = 0; a < dev->size; a++)
                {
#if defined(TARGET_CPU_M6502) || defined(TARGET_CPU_M6809)
                    m6502InstallFunc(cpu, (uint16_t)(dev->addr + a), devDispatch);
#else
                    if (dev->isIO)
                    {
                        // 8-bit port: mirror across all 256 pages so the access lands whatever the CPU
                        // put on A8-A15.  See the decode note in devDispatch().
                        if (dev->addr < 0x100)
                        {
                            uint32_t lo = (dev->addr + a) & 0xFF;
                            for (uint32_t page = 0; page < 0x100; page++)
                                cpu->_z80PSRAM->ioPtr[(page << 8) | lo] = (t_MemoryFunc)devDispatch;
                        }
                        else
                        {
                            cpu->_z80PSRAM->ioPtr[(dev->addr + a) & 0xFFFF] = (t_MemoryFunc)devDispatch;
                        }
                    }
                    else
                        MEMIO_SET(cpu, (uint16_t)(dev->addr + a), devDispatch);
#endif
                }

                if (deviceFuncMap[typeIdx].serviceCore == DEV_CORE0 && g_tickCount < DEVICE_MAX)
                    g_tickDev[g_tickCount++] = g_devCount;

                // Serial and printer devices carry bytes rather than levels, so each claims a USB CDC
                // channel which the Core 0 pump services.
                if (strcasecmp(dev->name, "MC6850") == 0 || strcasecmp(dev->name, "I8251") == 0)
                {
                    devClaimCdc(dev, devCdcChannel(dev, VSER_CHANNEL_A), g_devCount);
                }
                else if (strcasecmp(dev->name, "Z80DART") == 0)
                {
                    int base = devCdcChannel(dev, VSER_CHANNEL_A);
                    devClaimCdc(dev, base,     g_devCount);      // Channel A.
                    devClaimCdc(dev, base + 1, g_devCount);      // Channel B.
                }
                else if (strcasecmp(dev->name, "Centronics") == 0)
                {
                    devClaimCdc(dev, devCdcChannel(dev, VSER_CHANNEL_PRN), g_devCount);
                }

                debugf("Device: %s '%s' at %s 0x%04lX size %lu\r\n",
                       dev->name, dev->id, dev->isIO ? "IO" : "MEM",
                       (unsigned long)dev->addr, (unsigned long)dev->size);

                g_devCount++;
            }
        }
    }

    devRegisterCpuSignals();

    if (cpu->hostClkHz > 100000)
        g_hostClkHz = cpu->hostClkHz;

    // ---- Wire. ---------------------------------------------------------------------------------------
    ilArr = cJSON_GetObjectItem(z80_obj, "interlink");
    if (cJSON_IsArray(ilArr))
    {
        int count = cJSON_GetArraySize(ilArr);
        for (int idx = 0; idx < count && g_nodeCount < INTERLINK_MAX_NODES; idx++)
        {
            cJSON    *item = cJSON_GetArrayItem(ilArr, idx);
            cJSON    *jdst, *jsrc, *jop, *jenable;
            t_ilNode *n;

            if (!cJSON_IsObject(item))
                continue;

            jenable = cJSON_GetObjectItem(item, "enable");
            if (cJSON_IsNumber(jenable) && jenable->valueint != 1)
                continue;

            jdst = cJSON_GetObjectItem(item, "dst");
            jsrc = cJSON_GetObjectItem(item, "src");
            if (!cJSON_IsString(jdst) || !cJSON_IsArray(jsrc))
                continue;

            n = &g_node[g_nodeCount];
            memset(n, 0, sizeof(t_ilNode));
            n->enable = true;
            n->dst    = (int16_t)Signal_find(jdst->valuestring);
            if (n->dst < 0)
            {
                debugf("Interlink: unknown destination '%s', skipping\r\n", jdst->valuestring);
                continue;
            }

            // One driver per destination - a second node targeting the same input is a config error.
            {
                bool dup = false;
                for (int p = 0; p < g_nodeCount; p++)
                    if (g_node[p].dst == n->dst) dup = true;
                if (dup)
                {
                    debugf("Interlink: '%s' already driven, skipping duplicate\r\n", jdst->valuestring);
                    continue;
                }
            }

            {
                int srcCount = cJSON_GetArraySize(jsrc);
                for (int s = 0; s < srcCount && n->srcCount < INTERLINK_MAX_SRC; s++)
                {
                    cJSON      *jt = cJSON_GetArrayItem(jsrc, s);
                    const char *txt;
                    bool        invert = false;

                    if (!cJSON_IsString(jt))
                        continue;
                    txt = jt->valuestring;

                    if (*txt == '!')
                    {
                        invert = true;
                        txt++;
                    }

                    if (strcmp(txt, "0") == 0 || strcmp(txt, "1") == 0)
                    {
                        n->srcConst[n->srcCount]    = true;
                        n->srcConstVal[n->srcCount] = (*txt == '1');
                        n->src[n->srcCount]         = -1;
                    }
                    else
                    {
                        int h = Signal_find(txt);
                        if (h < 0)
                        {
                            debugf("Interlink: unknown source '%s', skipping term\r\n", txt);
                            continue;
                        }
                        n->srcConst[n->srcCount] = false;
                        n->src[n->srcCount]      = (int16_t)h;
                    }
                    n->srcInvert[n->srcCount] = invert;
                    n->srcCount++;
                }
            }

            if (n->srcCount == 0)
                continue;

            jop   = cJSON_GetObjectItem(item, "op");
            n->op = ilParseOp(cJSON_IsString(jop) ? jop->valuestring : NULL, n->srcCount);

            // Build the reverse index.
            for (int s = 0; s < n->srcCount; s++)
            {
                if (n->srcConst[s] || n->src[s] < 0)
                    continue;
                if (g_fanoutCount[n->src[s]] < 8)
                    g_fanout[n->src[s]][g_fanoutCount[n->src[s]]++] = (uint8_t)g_nodeCount;
            }

            g_nodeCount++;
        }
    }

    // Warn about inputs nobody drives - they will read their idle level, which is rarely what a user
    // intended for something like a DMA's RDY.
    for (int idx = 0; idx < g_sigCount; idx++)
    {
        bool driven = false;

        if (g_sig[idx].devIdx == -1 || g_sig[idx].dir != SIG_IN)
            continue;                       // cpu.* pins are not user-wired; everything else should be.
        for (int n = 0; n < g_nodeCount; n++)
            if (g_node[n].dst == idx) driven = true;

        if (!driven)
        {
            debugf("Interlink: %s.%s not connected, reads as %d (tie it with \"src\":[\"0\"] or [\"1\"])\r\n",
                   sigOwnerId(idx), g_sig[idx].decl->name, g_sig[idx].level ? 1 : 0);
        }
    }

    // Settle the netlist so every destination starts at the level its expression demands.
    if (g_nodeCount)
        ilSettleFrom(0);

    // Work out the interrupt priority order and install the acknowledge/RETI hooks.  Anything already
    // installed (an RS-232C card's SIO, for instance) is chained to rather than replaced.
    // Install the USB pump if any device claimed a channel, chaining to whatever was there before.
    for (int i = 0; i < CFG_TUD_CDC; i++)
    {
        if (g_cdcOwner[i] >= 0)
        {
            if (g_usbSerialPump != devicesUsbPump)
                g_prevUsbPump = g_usbSerialPump;
            g_usbSerialPump = devicesUsbPump;
            break;
        }
    }

    devicesBuildDaisy();
#ifdef TARGET_CPU_Z80
    if (g_daisyCount)
    {
        if (cpu->swIntAckVector != devicesIntAckHook)
            g_prevIntAck = cpu->swIntAckVector;
        if (cpu->swIntReti != devicesIntRetiHook)
            g_prevIntReti = cpu->swIntReti;

        cpu->swIntAckVector = devicesIntAckHook;
        cpu->swIntReti      = devicesIntRetiHook;
        devicesUpdateDaisy();
    }
#endif

    debugf("Devices: %d configured, %d signals, %d interlink nodes (%s tier: up to %d devices)\r\n",
           g_devCount, g_sigCount, g_nodeCount, DEVICES_TIER, DEVICE_MAX);

    return (true);
}


// ---------------------------------------------------------------------------------------------------
// Core 0 periodic tick.
//
// Free running device work (the CTC prescaler and down counters) runs here so that Core 1 - which is
// executing the Z80 - carries none of it.  It deliberately does NOT live in Core 0's cooperative main
// loop: that loop blocks for milliseconds at a time on SPI/SD work, which would wreck a CTC programmed
// for a millisecond tick.  A hardware alarm preempts it instead.
//
// The alarm is rescheduled to the soonest event any device has outstanding rather than running at a
// fixed rate, so nothing wakes when nothing is programmed.  The handler must stay short: advance
// counters, drive pins, return.  No SD, no PSRAM, no PIO.
// ---------------------------------------------------------------------------------------------------
#define DEV_TICK_MIN_US     20        // Floor, so an absurd time constant cannot livelock Core 0.
#define DEV_TICK_MAX_US     50000     // Ceiling, so the elapsed-time maths stays well inside 32 bits.

static int64_t devicesTickCb(alarm_id_t id, void *user);

static void devicesScheduleTick(void)
{
    uint32_t soonestUs = DEV_TICK_MAX_US;

    for (int idx = 0; idx < g_tickCount; idx++)
    {
        t_devInstance *dev = &g_dev[g_tickDev[idx]];
        uint32_t       cycles;
        uint32_t       us;

        if (dev->ctx == NULL)
            continue;

        if (strcasecmp(dev->name, "Z80CTC") == 0)
        {
            cycles = Z80CTC_cyclesToNextEvent((t_Z80CTC *)dev->ctx);
            if (cycles == 0)
                continue;                               // Nothing running on this device.
            us = (uint32_t)(((uint64_t)cycles * 1000000ULL) / (uint64_t)g_hostClkHz);
        }
        else if (strcasecmp(dev->name, "PIT8253") == 0)
        {
            us = PIT8253_usToNextEvent((t_PIT8253 *)dev->ctx);
            if (us == 0)
                continue;
        }
        else
        {
            continue;
        }

        if (us < soonestUs)
            soonestUs = us;
    }

    if (soonestUs < DEV_TICK_MIN_US)
        soonestUs = DEV_TICK_MIN_US;

    add_alarm_in_us(soonestUs, devicesTickCb, NULL, true);
}

static int64_t devicesTickCb(alarm_id_t id, void *user)
{
    uint64_t now = time_us_64();
    uint64_t elapsedUs;
    uint32_t phiCycles;

    (void)id;
    (void)user;

    if (!g_tickRunning)
        return (0);

    elapsedUs    = now - g_tickLastUs;
    g_tickLastUs = now;

    if (elapsedUs > DEV_TICK_MAX_US * 4)
        elapsedUs = DEV_TICK_MAX_US;                    // A long stall must not fire a burst of counts.

    // Phi is the host clock: a real CTC keeps counting through DMA bursts, wait states and HALT, so
    // wall clock is the faithful time base here (see VIRTUAL_Z80CTC_Z80PIO_DESIGN.md section 4.8).
    phiCycles = (uint32_t)((elapsedUs * (uint64_t)g_hostClkHz) / 1000000ULL);

    if (phiCycles)
    {
        for (int idx = 0; idx < g_tickCount; idx++)
        {
            t_devInstance *dev = &g_dev[g_tickDev[idx]];
            if (dev->ctx == NULL)
                continue;
            if (strcasecmp(dev->name, "Z80CTC") == 0)
                Z80CTC_advance((t_Z80CTC *)dev->ctx, phiCycles);
        }
    }

    // The 8253 keeps its own wall clock reference internally, so it is advanced unconditionally.
    for (int idx = 0; idx < g_tickCount; idx++)
    {
        t_devInstance *dev = &g_dev[g_tickDev[idx]];
        if (dev->ctx && strcasecmp(dev->name, "PIT8253") == 0)
            PIT8253_tick((t_PIT8253 *)dev->ctx);
    }

    devicesScheduleTick();
    return (0);                                          // Rescheduled explicitly above.
}

void devicesStartCore0Tick(void)
{
    if (g_tickCount == 0 || g_tickRunning)
        return;

    g_tickLastUs  = time_us_64();
    g_tickRunning = true;
    devicesScheduleTick();

    debugf("Devices: Core 0 tick started for %d device(s), host clock %lu Hz\r\n",
           g_tickCount, (unsigned long)g_hostClkHz);
}


// ---------------------------------------------------------------------------------------------------
// MSM5832 wall-clock synchronisation.
//
// The RP2350 has no battery-backed clock and nothing sets its system time, so time(NULL) counts
// from the boot epoch. The ESP32 does know the time - the browser POSTs it on every page load and
// gateway SNTP sets it on WiFi got-IP - so the RTC devices fetch it over the IPC link and fold it
// into their existing guest-settable offset. Called from the Core 0 USB polling loop: FSPI must
// not be touched from Core 1, and the Core 0 device tick runs in interrupt context.
//
// Rate limited to one attempt every 10 seconds until every instance is synchronised (the ESP32's
// own clock may only sync some time after boot); after that the cost is a single time compare per
// call. A clock the guest has already set is respected: the instance is marked valid without its
// offset being overwritten.
// ---------------------------------------------------------------------------------------------------
void devicesTimeSync(void)
{
    static uint64_t nextTryUs = 0;
    static bool     busy      = false;
    uint64_t        epoch;
    bool            synced;
    bool            wanted    = false;
    uint64_t        nowUs     = time_us_64();

    if (busy || nowUs < nextTryUs)
        return;
    nextTryUs = nowUs + 10000000ull;

    for (int i = 0; i < g_devCount; i++)
        if (g_dev[i].ctx && strcasecmp(g_dev[i].name, "MSM5832") == 0 &&
            !((t_MSM5832 *)g_dev[i].ctx)->timeValid)
            wanted = true;
    if (!wanted)
        return;

    busy = true;
    if (ESP_getTime(&epoch, &synced) && synced)
    {
        for (int i = 0; i < g_devCount; i++)
        {
            if (g_dev[i].ctx == NULL || strcasecmp(g_dev[i].name, "MSM5832") != 0)
                continue;
            t_MSM5832 *rtc = (t_MSM5832 *)g_dev[i].ctx;
            if (rtc->timeValid)
                continue;
            // Only take the ESP32's time when the guest has not already set the clock itself.
            if (rtc->epochOffsetSec == 0)
                rtc->epochOffsetSec = epoch - (uint64_t)time(NULL);
            MSM5832_setTimeValid(rtc, true);
            debugf("Devices: %s wall clock set from the ESP32\r\n", g_dev[i].id);
        }
    }
    busy = false;
}


// ---------------------------------------------------------------------------------------------------
// Interrupt daisy chain.
//
// Priority is EXTERNAL first, then internal.  A real chip on the host bus has its own IEI/IEO pins
// which we cannot see or arbitrate with - there is no GPIO for them - so external hardware is always
// treated as upstream of the virtual chain.  At acknowledge time the physical /INT line decides: if
// something out there is asserting it, the vector comes from a real bus cycle; only when the bus is
// quiet do the virtual devices get to answer.
//
// Within the virtual chain, order comes from the IEI/IEO wiring: a device whose IEI is fed by another
// device's IEO sits below it.  A device whose IEI is low is blocked by a higher priority device which
// is interrupting or being serviced, exactly as the hardware behaves.
// ---------------------------------------------------------------------------------------------------

// Work out the chain order from the interlink, falling back to declaration order.
#ifdef TARGET_CPU_Z80
static void devicesBuildDaisy(void)
{
    int predecessor[DEVICE_MAX];
    bool placed[DEVICE_MAX];

    g_daisyCount = 0;
    for (int i = 0; i < DEVICE_MAX; i++) { predecessor[i] = -1; placed[i] = false; }

    // A node driving this device's IEI from another device's IEO makes that device our predecessor.
    for (int d = 0; d < g_devCount; d++)
    {
        const t_DeviceFuncMap *type = &deviceFuncMap[g_dev[d].typeIdx];
        int                    iei;

        if (type->pinIEI == 0xFF || type->intAckFuncPtr == NULL)
            continue;

        iei = g_dev[d].sigBase + type->pinIEI;
        for (int n = 0; n < g_nodeCount; n++)
        {
            if (g_node[n].dst != iei || g_node[n].srcCount != 1 || g_node[n].srcConst[0])
                continue;
            {
                int src = g_node[n].src[0];
                if (src < 0)
                    continue;
                if (g_sig[src].devIdx >= 0 && g_sig[src].devIdx != d &&
                    deviceFuncMap[g_dev[g_sig[src].devIdx].typeIdx].pinIEO == g_sig[src].pinIdx)
                {
                    predecessor[d] = g_sig[src].devIdx;
                }
                else if (g_sig[src].devIdx == d)
                {
                    // A device wired to its own IEO is its own predecessor, so it would never satisfy the
                    // "wait for whoever is above me" test and would silently vanish from the chain.  Treat
                    // it as a chain head, which is what a lone device is.
                    debugf("Interlink: %s.IEI is driven by its own IEO - treating it as the chain head\r\n",
                           g_dev[d].id);
                }
            }
        }
    }

    // Heads first (nothing above them), then follow each chain down.
    for (int pass = 0; pass < g_devCount; pass++)
    {
        for (int d = 0; d < g_devCount; d++)
        {
            const t_DeviceFuncMap *type = &deviceFuncMap[g_dev[d].typeIdx];

            if (placed[d] || type->intAckFuncPtr == NULL)
                continue;
            if (predecessor[d] >= 0 && !placed[predecessor[d]])
                continue;                       // Wait until whoever is above us has been placed.

            g_daisy[g_daisyCount++] = d;
            placed[d] = true;
        }
    }

    if (g_daisyCount)
    {
        debugf("Devices: interrupt priority");
        for (int i = 0; i < g_daisyCount; i++)
            debugf(" %s%s", i ? "> " : "", g_dev[g_daisy[i]].id);
        debugf("\r\n");
    }
}

// IEO is high only when IEI is high and this device is neither interrupting nor being serviced.
// Driving it lets the interlink carry the block down to the next device's IEI.
static void devicesUpdateDaisy(void)
{
    for (int i = 0; i < g_daisyCount; i++)
    {
        t_devInstance         *dev  = &g_dev[g_daisy[i]];
        const t_DeviceFuncMap *type = &deviceFuncMap[dev->typeIdx];
        bool                   pending = false, inService = false, iei = true;

        if (type->intStateFuncPtr)
            type->intStateFuncPtr(dev, &pending, &inService);
        if (type->pinIEI != 0xFF)
            iei = Signal_level(dev->sigBase + type->pinIEI);

        if (type->pinIEO != 0xFF)
            Signal_drive(dev->sigBase + type->pinIEO, iei && !(pending || inService));
    }
}

// True while real hardware on the host bus is pulling /INT low.  GPIO33 is bit 1 of gpio_hi_in.
static inline bool devicesExternalInt(void)
{
    return ((((sio_hw_t *)0xd0000000)->gpio_hi_in & 2u) == 0u);
}

// INTA: supply the vector of the highest priority virtual device which is interrupting and not blocked.
static uint8_t __not_in_flash_func(devicesIntAckHook)(t_CPU *cpu)
{
    // External devices are upstream of the whole virtual chain (see the note above), so if one of them
    // is asserting /INT it owns this acknowledge and the vector must come from the real bus.
    if (devicesExternalInt())
        return (Z80CPU_fetchPhysicalIntVectorIM02(cpu, cpu->_Z80.pc.uint16_value));

    for (int i = 0; i < g_daisyCount; i++)
    {
        t_devInstance         *dev  = &g_dev[g_daisy[i]];
        const t_DeviceFuncMap *type = &deviceFuncMap[dev->typeIdx];
        bool                   pending = false, inService = false;

        if (type->intStateFuncPtr)
            type->intStateFuncPtr(dev, &pending, &inService);
        if (!pending)
            continue;

        // Blocked by something higher up the chain.
        if (type->pinIEI != 0xFF && !Signal_level(dev->sigBase + type->pinIEI))
            continue;

        {
            uint8_t vector = type->intAckFuncPtr(dev);
            devicesUpdateDaisy();
            return (vector);
        }
    }

    // Nothing of ours owns it - give whatever was installed before us (an RS-232C card's SIO, say) its
    // turn, and fall back to a physical fetch if there is nothing.
    if (g_prevIntAck)
        return (g_prevIntAck(cpu));

    return (Z80CPU_fetchPhysicalIntVectorIM02(cpu, cpu->_Z80.pc.uint16_value));
}

// RETI: clear the highest in-service latch, then let anything installed before us do the same.
static void __not_in_flash_func(devicesIntRetiHook)(t_CPU *cpu)
{
    for (int i = 0; i < g_daisyCount; i++)
    {
        t_devInstance         *dev  = &g_dev[g_daisy[i]];
        const t_DeviceFuncMap *type = &deviceFuncMap[dev->typeIdx];
        bool                   pending = false, inService = false;

        if (type->intStateFuncPtr)
            type->intStateFuncPtr(dev, &pending, &inService);

        if (inService && type->intRetiFuncPtr)
        {
            type->intRetiFuncPtr(dev);
            devicesUpdateDaisy();
            break;                              // Only the highest in-service latch is cleared.
        }
    }

    if (g_prevIntReti)
        g_prevIntReti(cpu);
}

#endif  // TARGET_CPU_Z80 (daisy chain + IM2 hooks)

void __not_in_flash_func(devicesPoll)(t_CPU *cpu)
{
    for (int idx = 0; idx < g_devCount; idx++)
    {
        const t_DeviceFuncMap *type = &deviceFuncMap[g_dev[idx].typeIdx];
        if (type->pollFuncPtr)
            type->pollFuncPtr(cpu, &g_dev[idx]);
    }
}

void devicesReset(t_CPU *cpu)
{
    for (int idx = 0; idx < g_devCount; idx++)
    {
        const t_DeviceFuncMap *type = &deviceFuncMap[g_dev[idx].typeIdx];
        if (type->resetFuncPtr)
            type->resetFuncPtr(cpu, &g_dev[idx]);
    }
}

bool devicesPresent(void)
{
    return (g_devCount > 0);
}

int devicesCount(void)
{
    return (g_devCount);
}

t_devInstance *devicesAt(int idx)
{
    if (idx < 0 || idx >= g_devCount)
        return (NULL);
    return (&g_dev[idx]);
}

t_devInstance *devicesFindById(const char *id)
{
    for (int idx = 0; idx < g_devCount; idx++)
    {
        if (strcasecmp(g_dev[idx].id, id) == 0)
            return (&g_dev[idx]);
    }
    return (NULL);
}
