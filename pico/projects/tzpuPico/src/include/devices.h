/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            devices.h
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     Virtual device framework and signal interlink.
//                  A 'device' is a chip - instance state, a lifecycle, a decode address and a set of
//                  declared pins - configured from the "device" array in config.json and independent of
//                  any machine persona. The 'interlink' is a small netlist which wires those pins to each
//                  other, to the CPU, or to a constant level.
//
//                  Devices are peers of the driver/interface-card mechanism, not a replacement for it.
//                  Where a chip is used by both (e.g. the Z80 SIO), the IC module is the shared code and
//                  neither side owns it.
//
//                  See docs/VIRTUAL_Z80DMA_DESIGN.md sections 3 and 5 for the full design.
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

#ifndef DEVICES_H
#define DEVICES_H

#include <stdint.h>
#include <stdbool.h>
#include "cJSON.h"
#include "cpu.h"           // t_CPU: the Z80, 6502 or 6809 core, selected by TARGET_CPU_M6502 / _M6809. The framework is
                           // CPU-neutral; devices.c holds the small CPU-specific part (decode install, IRQ).

// ---------------------------------------------------------------------------------------------------
// Limits. All storage is static - no allocation on any hot path.
// ---------------------------------------------------------------------------------------------------
// Instance limits are per BUILD TARGET, because the state arrays below are sized by them and they
// dominate this firmware's static RAM (one Z80 DART instance alone holds two channels' buffers, ~4K).
// The device framework exists for the Open / Base targets - a board of the user's own design, made of
// catalogue chips - so those get the full catalogue depth, up to what the RAM allows. A machine target
// (Sharp, Tatung, the BBC) has its hardware in its persona and must keep a wide margin of RAM free for
// RAM-resident code and future state, so it gets a small tier: a few chips beside the machine. The
// Amstrad keeps the framework compiled in with no devices at all (its DRAM shadow needs the room).
//
//   tier      targets              devices  serial  printer  pins  nodes  trace   static
//   full      BaseZ80, OpenZ80     12       12      12       192   96     2048    ~113K  (230K+ RAM free)
//   open-6502 Open6502             12       6       4        192   96     2048    ~62K
//   full-6502 Base6502             8        4       2        160   80     1024    ~40K   (the 6502 image is larger)
//   small     SharpZ80, TatungZ80, 4        1       1        96    48     256     ~15K
//             BBC6502, Apple6502
//   none      AmstradZ80           1        1       1        32    8      64
#if defined(TARGET_MODEL_AMSTRAD)
#define DEVICES_TIER            "none"
#define DEVICE_MAX              1       // Framework compiled in, but no virtual devices on this machine.
#define DEVICE_SERIAL_MAX       1
#define DEVICE_PRN_MAX          1
#define DEVICE_SIGNALS_MAX      32      // Only the CPU pseudo-device declares pins here (9 in practice).
#define INTERLINK_MAX_NODES     8       // No interlinks are declared on this machine.
#define DEVICE_TRACE_MAX        64
#elif defined(TARGET_MODEL_SHARP) || defined(TARGET_MODEL_TATUNG) || defined(TARGET_MODEL_NABU) || defined(TARGET_MODEL_BBC) || defined(TARGET_MODEL_APPLE)
#define DEVICES_TIER            "small"
#define DEVICE_MAX              4       // A few chips beside the machine's own hardware.
#define DEVICE_SERIAL_MAX       1       // One Z80 DART / 8251 / 68B50.
#define DEVICE_PRN_MAX          1       // One Centronics port.
#define DEVICE_SIGNALS_MAX      96      // Four devices of up to 24 pins (PPI) each.
#define INTERLINK_MAX_NODES     48
#define DEVICE_TRACE_MAX        256     // 1.5K: a driver's register conversation, not a whole boot.
#elif defined(TARGET_CPU_M6502) && defined(TARGET_MODEL_OPEN)
// Open6502: no host machine, so the RAM a machine target keeps in reserve goes to the framework - a
// board built from catalogue chips. OpenZ80's device count, signal and trace depth; the serial and
// printer pools are halved because the 6502 image is larger (a Z80 DART instance is ~4K, and only
// three USB serial ports exist to bridge channels to anyway). At the OpenZ80 pools the image left
// under 15K of RAM free; at these the largest (debug shell) image keeps ~55K free.
#define DEVICES_TIER            "open-6502"
#define DEVICE_MAX              12
#define DEVICE_SERIAL_MAX       6
#define DEVICE_PRN_MAX          4
#define DEVICE_SIGNALS_MAX      192
#define INTERLINK_MAX_NODES     96
#define DEVICE_TRACE_MAX        2048
#elif defined(TARGET_CPU_M6809)
// Base6809: the full-6502 pools - the same memory-mapped framework on a CPU image of similar size.
#define DEVICES_TIER            "full-6809"
#define DEVICE_MAX              8
#define DEVICE_SERIAL_MAX       4
#define DEVICE_PRN_MAX          2
#define DEVICE_SIGNALS_MAX      160
#define INTERLINK_MAX_NODES     80
#define DEVICE_TRACE_MAX        1024
#elif defined(TARGET_CPU_M6502)
#define DEVICES_TIER            "full-6502"
#define DEVICE_MAX              8
#define DEVICE_SERIAL_MAX       4
#define DEVICE_PRN_MAX          2
#define DEVICE_SIGNALS_MAX      160
#define INTERLINK_MAX_NODES     80
#define DEVICE_TRACE_MAX        1024
#else
#define DEVICES_TIER            "full"
#define DEVICE_MAX              12      // Maximum device instances in one configuration.
#define DEVICE_SERIAL_MAX       DEVICE_MAX
#define DEVICE_PRN_MAX          DEVICE_MAX
#define DEVICE_SIGNALS_MAX      192     // Total declared pins across all instances (plus pseudo-device).
                                        // A Z80PIO alone declares 23, so this must scale with DEVICE_MAX:
                                        // eight devices plus the CPU already used 84 of the previous 96.
#define INTERLINK_MAX_NODES     96      // Maximum wires.
// 2048 entries (~12KB) rather than a token 64: one X1 floppy boot programs the DMA around 1700 times,
// and a 64-entry window shows only the last few - which during the 1M-disk hunt meant the ring always
// held the failure's aftermath and never the divergence.  Sized to hold a WHOLE boot for diffing
// against a reference trace.
#define DEVICE_TRACE_MAX        2048
#endif
#define INTERLINK_MAX_SRC       8       // Maximum source terms feeding one destination.
#define INTERLINK_MAX_SETTLE    8       // Iterations allowed for a net to settle (cross-coupled gates).
#define DEVICE_ID_LEN           12      // Instance id, e.g. "dma0".

// Signal direction, from the device's point of view.
enum { SIG_IN = 0, SIG_OUT = 1, SIG_BIDIR = 2 };

// Interlink operators. BUF/NOT take one source; the rest take two or more.
enum { IL_BUF = 0, IL_NOT, IL_AND, IL_OR, IL_NAND, IL_NOR, IL_XOR, IL_XNOR };

// Which CPU buses a device can sit on. A Z80 DMA needs the Z80's bus-request/acknowledge cycle and
// the Sharp WD1773 card wrapper speaks the MZ floppy queues, so they are Z80 only; everything else is a
// chip with a plain register interface that a 6502 board decodes in memory space (its interrupt line
// becomes a level on cpu.IRQ or an edge on cpu.NMI, there being no acknowledge cycle on a 6502).
#define DEV_BUS_Z80     0x01
#define DEV_BUS_6502    0x02
#define DEV_BUS_6809    0x04            // pico6809 only (the catalogue's "any" devices also serve a 6809 board).
#define DEV_BUS_ANY     (DEV_BUS_Z80 | DEV_BUS_6502)

// Which core performs a device's free-running internal processing.
// CORE1 devices are serviced synchronously with the Z80; CORE0 devices tick from a hardware alarm so the
// Z80 hot path carries no per-device work.  See VIRTUAL_Z80DMA_DESIGN.md section 5.7.
enum { DEV_CORE1 = 0, DEV_CORE0 = 1 };

// ---------------------------------------------------------------------------------------------------
// One declared pin on a device type.
// ---------------------------------------------------------------------------------------------------
typedef struct
{
    const char *name;          // Pin name as used in an interlink reference, e.g. "RDY".
    const char *label;         // Human readable description, for the web GUI and dbgsh.
    uint8_t     dir;           // SIG_IN | SIG_OUT | SIG_BIDIR.
    bool        activeLow;     // Documentation/diagnostics only - the net always carries the pin LEVEL.
    bool        idleLevel;     // Level presented when an input is left unwired (the real pull-up/down).
    bool        openDrain;     // Output wire-ANDs with others on a shared net (e.g. /INT, /BUSREQ).
} t_devSignalDecl;

// ---------------------------------------------------------------------------------------------------
// A configured device instance.
// ---------------------------------------------------------------------------------------------------
typedef struct t_devInstance t_devInstance;

struct t_devInstance
{
    const char     *name;                  // Device type name, e.g. "Z80DMA".
    char            id[DEVICE_ID_LEN];     // Instance id, e.g. "dma0".
    int             typeIdx;               // Index into deviceFuncMap[].
    bool            enable;
    bool            isIO;                  // true = decoded in I/O space, false = memory space.
    uint32_t        addr;                  // Base address of the decode.
    uint32_t        size;                  // Number of addresses decoded.
    uint32_t        mirror;                // Repeat the decode every N addresses (0 = none).
    bool            busack;                // Assert /BUSACK while this device owns the bus.
    uint32_t        maxBurst;              // Guard: maximum bytes held per uninterrupted burst.
    uint32_t        refreshEvery;          // Interleave a DRAM refresh every N bytes (0 = off).
    bool            trace;
    int             sigBase;               // First index of this instance's pins in the global table.
    void           *ctx;                   // Device instance state (e.g. t_Z80DMA *).
    void           *json;                  // cJSON node for this instance, so an Init can read its own
                                           // device specific keys (e.g. SignalPort's in[]/out[] lists).
};

// ---------------------------------------------------------------------------------------------------
// Device type entry points.
// ---------------------------------------------------------------------------------------------------
typedef uint8_t (*t_DeviceInitFunc)  (t_CPU *cpu, t_devInstance *dev);
typedef void    (*t_DeviceResetFunc) (t_CPU *cpu, t_devInstance *dev);
typedef uint8_t (*t_DeviceReadFunc)  (t_CPU *cpu, t_devInstance *dev, uint32_t offset);
typedef void    (*t_DeviceWriteFunc) (t_CPU *cpu, t_devInstance *dev, uint32_t offset, uint8_t data);
typedef void    (*t_DeviceSignalFunc)(t_CPU *cpu, t_devInstance *dev, uint8_t pin, bool level);
typedef void    (*t_DevicePollFunc)  (t_CPU *cpu, t_devInstance *dev);

// Interrupt daisy chain.  intState reports whether this device wants an interrupt and whether one of
// its interrupts is already being serviced; intAck takes the acknowledge and returns the vector;
// intReti is the end-of-interrupt notification.  All three may be NULL for a device with no interrupt.
typedef void    (*t_DeviceIntStateFunc)(t_devInstance *dev, bool *pending, bool *inService);
typedef uint8_t (*t_DeviceIntAckFunc)  (t_devInstance *dev);
typedef void    (*t_DeviceIntRetiFunc) (t_devInstance *dev);

typedef struct
{
    const char            *devName;        // Name matched against the "name" key in config.json.
    const char            *title;          // Plain language name for the GUI catalogue.
    const char            *blurb;          // One line description of what the device does.
    uint8_t                serviceCore;    // DEV_CORE1 | DEV_CORE0.
    uint8_t                buses;          // DEV_BUS_* mask: which CPUs this device may be configured on.
    const t_devSignalDecl *signals;
    uint8_t                signalCount;
    t_DeviceInitFunc       initFuncPtr;
    t_DeviceResetFunc      resetFuncPtr;
    t_DeviceReadFunc       readFuncPtr;    // Z80 read of a decoded address.
    t_DeviceWriteFunc      writeFuncPtr;   // Z80 write to a decoded address.
    t_DeviceSignalFunc     signalFuncPtr;  // An input pin changed level (may be NULL).
    t_DevicePollFunc       pollFuncPtr;    // Core 1 background poll, from the Z80 loop (may be NULL).
                                           // For devices with asynchronous work such as SD card I/O.
    t_DeviceIntStateFunc   intStateFuncPtr;
    t_DeviceIntAckFunc     intAckFuncPtr;
    t_DeviceIntRetiFunc    intRetiFuncPtr;
    uint8_t                pinIEI;         // Index of the IEI pin, or 0xFF if the device has none.
    uint8_t                pinIEO;         // Index of the IEO pin, or 0xFF.
} t_DeviceFuncMap;

// ---------------------------------------------------------------------------------------------------
// Public API.
// ---------------------------------------------------------------------------------------------------

// Parse the "device" (or "devices") and "interlink" arrays of a z80 configuration object and instantiate
// everything.  Called once from Z80CPU_configFromJSON() after the memory and IO maps are applied, so a
// device's decode is authoritative over a blanket region.
bool devicesConfigFromJSON(t_CPU *cpu, cJSON *z80_obj);

// Reset every configured device (called from the Z80 reset path).
void devicesReset(t_CPU *cpu);

// Core 1 background poll, called from the Z80 emulation loop alongside the driver polls.
void devicesPoll(t_CPU *cpu);

// True when at least one device is configured - lets callers skip everything at zero cost.
bool devicesPresent(void);

// Instance lookup by id, e.g. "dma0".  NULL if not found.
t_devInstance *devicesFindById(const char *id);

// Start the Core 0 periodic tick.  MUST be called from Core 0 (main.c) after Core 1 has been launched -
// it claims a hardware alarm, and the alarm fires on whichever core claimed it.  Free running device
// work (the CTC prescaler and down counters) runs from there so the Z80 hot path carries none of it.
void devicesStartCore0Tick(void);

// Core 0 housekeeping that needs the ESP32 link - currently MSM5832 wall-clock synchronisation.
// Rate limited internally (one attempt every 10 seconds until every instance is synchronised),
// so it is safe and cheap to call from any Core 0 polling loop. Never call from Core 1 or from
// interrupt context: it performs an FSPI transaction.
void devicesTimeSync(void);

// Number of configured instances and indexed access, for dbgsh.
int            devicesCount(void);
t_devInstance *devicesAt(int idx);

// ---------------------------------------------------------------------------------------------------
// Device I/O trace.  A ring of the most recent accesses seen by the address decoder, recorded with a
// handful of instructions and NO printing - a debugf from the decode path stalls the core for long
// enough to change the behaviour under investigation, which is precisely the trap that made the X1
// cassette bring-up so slow.  Read it back afterwards with the shell's "dev trace".
// ---------------------------------------------------------------------------------------------------
// 2048 entries (~12KB) rather than a token 64: one X1 floppy boot programs the DMA around 1700 times,
// and a 64-entry window shows only the last few - which during the 1M-disk hunt meant the ring always
// held the failure's aftermath and never the divergence.  Sized to hold a WHOLE boot for diffing
// against a reference trace.
// The trace ring was widened to 2048 for the X1 Z80DMA work.  That is 12K of RAM for a facility the
// Amstrad target never uses, so it keeps the original depth.

typedef struct {
    uint16_t addr;          // Address as the Z80 presented it.
    uint8_t  value;         // Value returned to the Z80 (read) or written by it.
    uint8_t  isRead  : 1;   // 1 = read, 0 = write.
    uint8_t  claimed : 1;   // 1 = a device decoded it, 0 = fell through the decoder.
    int8_t   devIdx;        // Which device claimed it, -1 if none.
} t_devTraceEntry;

// ---------------------------------------------------------------------------------------------------
// Built-in devices.  Hardware that is PART OF A MACHINE - the X1 turbo's floppy DMA at 0x1F80, say - is
// not something a user should have to discover and wire up by hand in the Devices editor before their
// 1M disks will boot.  A driver declares such hardware during its own init and it is then instantiated
// exactly like a configured device, so `dev`, `dev <id>` and the I/O trace all work on it unchanged.
//
// A user entry with the same id or the same address wins, so an existing hand-built configuration keeps
// working and stays editable.  Requests must be made BEFORE devicesConfigFromJSON() runs - which is the
// natural order, since driver init already precedes it.
// ---------------------------------------------------------------------------------------------------
#define DEVICE_BUILTIN_MAX  4                               // Built-in devices one persona may declare.
#define DEVICE_BUILTIN_LINKS 8                              // Interlink connections they may declare.

bool devicesRequestBuiltin(const char *typeName, const char *id, uint32_t addr, uint32_t size,
                           bool isIO, bool busack, uint32_t maxBurst);
bool devicesRequestLink(const char *dstPin, const char *srcPin);

void devicesTraceEnable(bool on);                           // Start/stop recording (off at boot).
bool devicesTraceEnabled(void);
void devicesTraceClear(void);
int  devicesTraceCount(void);                               // Entries held, newest last.
const t_devTraceEntry *devicesTraceAt(int idx);             // 0 = oldest held.

// ---------------------------------------------------------------------------------------------------
// Signal API.  A handle is an index into the global signal table; -1 means "not found".
// Levels are ELECTRICAL - 1 = high.  Polarity stays in the device (see VIRTUAL_Z80DMA_DESIGN.md 5.3).
// ---------------------------------------------------------------------------------------------------
int  Signal_find(const char *ref);                          // "dma0.RDY" -> handle.
int  Signal_findPin(t_devInstance *dev, const char *pin);   // Instance + pin name -> handle.
void Signal_drive(int handle, bool level);                  // A device sets one of ITS OUTPUT levels.
bool Signal_level(int handle);                              // Current level of any pin.
void Signal_setDir(int handle, bool isOutput);              // Runtime direction of a SIG_BIDIR pin.

// Diagnostics used by dbgsh.
// ---------------------------------------------------------------------------------------------------
// Driver-owned signals.
//
// Catalogue devices get their pins from their type declaration, but a driver or interface card has wires
// too - an FDC's DRQ and INTRQ are exactly what another chip (a DMA) needs to see.  A driver registers its
// pins here and they join the same signal table, so the user wires them in the persona interlink exactly
// like a device's: {"dst":"fddma.RDY", "src":["x1fdc.DRQ"]}.
//
// The owner drives its OUTPUT pins with Signal_drive(base + pin, level).  Levels arriving on its INPUT pins
// are delivered through the callback.
// ---------------------------------------------------------------------------------------------------
#define SIGNAL_OWNER_MAX    8

typedef void (*t_sigOwnerFunc)(void *ctx, uint8_t pin, bool level);

int Signal_registerPins(const char *ownerId, const t_devSignalDecl *decls, int count,
                        t_sigOwnerFunc signalFuncPtr, void *ctx);

int         Signal_count(void);
const char *Signal_nameAt(int handle, const char **devIdOut);
uint8_t     Signal_dirAt(int handle);

#endif  // DEVICES_H
