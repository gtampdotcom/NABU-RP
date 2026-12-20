/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            cpu.h
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     CPU-neutral selector for the shared support layer.
//                  picoZ80 and pico6502 share FSPI.c, ESP.c, usb_bridge.c, psram.c, cJSON.c and
//                  FaultHandlers.c verbatim. Of those only ESP.c needs to reach into the CPU
//                  object — it reports the running configuration (clock, drive counts, active
//                  drivers) to the ESP32 in the INF payload for the web GUI.
//
//                  Rather than fork ESP.c per product, this header picks the concrete CPU header
//                  and gives it the neutral name t_CPU. The fields ESP.c touches are therefore a
//                  contract that both t_Z80CPU and t_M6502CPU must honour; see the list below.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Aug 2026 v1.0 - Initial write, introduced when the pico6502 (Base6502) model
//                                  was brought back onto the current shared support layer.
//                  Oct 2026 v1.1 - pico6809: TARGET_CPU_M6809 selects t_M6809CPU; TARGET_CPU_Z80 is
//                                  derived for Z80-only blocks in shared code.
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

#ifndef CPU_H
#define CPU_H

// Fields the shared support layer expects on t_CPU:
//   _drivers              t_drivers   — active driver table, for the INF driver summary string
//   hostClkHz             uint32_t    — measured host bus clock
//   emulSpeedHz           uint32_t    — measured emulation speed
//   floppyDriveCount      uint8_t     — virtual floppy drives present (0 = unknown)
//   quickDiskDriveCount   uint8_t     — virtual QD drives present (0 = hide QD menu)
//   cmtActive             bool        — virtual cassette present (0 = hide CMT menu)
//   floppyReal            bool        — FDC deck mode, 0 virtual / 1 real
//   qdReal                bool        — QD deck mode, 0 virtual / 1 real
//   floppySides           int32_t     — sides per virtual floppy drive (1; 2 = the GUI offers Side A/B per drive)

// TARGET_CPU_Z80 is derived, never set by a build: it is what "neither M6502 nor M6809" means, so a
// Z80-only block in shared code is #ifdef TARGET_CPU_Z80 rather than #ifndef <every other CPU>. Files
// that test it must include this header first.
#if !defined(TARGET_CPU_M6502) && !defined(TARGET_CPU_M6809)
  #define TARGET_CPU_Z80
#endif

#if defined(TARGET_CPU_M6502)
  #include "M6502CPU.h"
  typedef t_M6502CPU t_CPU;
#elif defined(TARGET_CPU_M6809)
  #include "M6809CPU.h"
  typedef t_M6809CPU t_CPU;
#else
  #include "Z80CPU.h"
  typedef t_Z80CPU t_CPU;
#endif

// ---------------------------------------------------------------------------
// Memory-model accessors
// ---------------------------------------------------------------------------
// Both CPUs use the same memory model — a block table in fast SRAM mapping each MEMORY_BLOCK_SIZE
// slice of the address space to a type + address, plus a PSRAM pool holding the banked RAM and the
// memPtr / memioPtr / ioPtr indirection tables. Only the field names differ, and the PSRAM struct
// types differ in name while agreeing member for member. These macros hide that, so the debug
// shell's memory commands are genuinely CPU-neutral rather than duplicated.
#if defined(TARGET_CPU_M6502) || defined(TARGET_CPU_M6809)
  #define CPU_MEMBANKPTR(cpu) ((cpu)->_SRAM.membankPtr)
  #define CPU_PSRAM(cpu)      ((cpu)->_PSRAM)
#else
  #define CPU_MEMBANKPTR(cpu) ((cpu)->_membankPtr)
  #define CPU_PSRAM(cpu)      ((cpu)->_z80PSRAM)
#endif

// ---------------------------------------------------------------------------
// CPU operations table
// ---------------------------------------------------------------------------
// Everything the debug shell needs that genuinely differs between processors: the register file,
// the instruction encoding, and the handful of bus operations whose names differ. dbgsh.c is
// compiled once and calls through this, so adding a third CPU means implementing this table rather
// than editing the shell.
//
// Exactly one instance exists per firmware image, selected at compile time (see the bottom of
// dbgsh.c), so the indirection costs a load rather than a real virtual dispatch.

// Memory read callback used while disassembling. The shell selects one of several — physical bus,
// banked PSRAM, raw pointer — so the same disassembler serves 'dis p', 'dis v' and friends.
typedef uint8_t (*t_CpuDisRead)(t_CPU *cpu, uint16_t addr);

typedef struct
{
    // --- Identity and capabilities -----------------------------------------
    const char *name;               // "Z80" / "6502", used in banners and prompts.
    const char *flagNames;          // Flag letters, MSB first: "SZYHXPNC" / "NV-BDIZC".

    // Commands that make no sense for a CPU are hidden from 'help' and refused if typed, rather
    // than silently doing something meaningless.
    bool hasIoSpace;                // Separate I/O address space (IN/OUT). False on the 6502, whose
                                    // peripherals are memory mapped — 'in', 'out' and 'iomap' are
                                    // therefore not offered.
    bool hasM1Cycle;                // Distinct opcode-fetch cycle that can take extra wait states,
                                    // so 'fwait' applies. The 6502 flags its fetch with SYNC but
                                    // has no equivalent wait-state insertion.
    bool hasInterruptModes;         // Z80 IM 0/1/2 plus the I vector register; drives 'intcount'.

    // --- Register file ------------------------------------------------------
    void     (*regsDump)(t_CPU *cpu);                                  // 'regs'
    // 'set <reg> <value>'. The value stays a string because each CPU parses it differently — a
    // Z80 takes "set flags SZ-H-PNC" as a positional mask, a 6502 the same for P. Returns false
    // if the name is not a register, which is how cmdSet falls through to its map targets.
    bool     (*regSet)(t_CPU *cpu, const char *name, const char *valStr);
    uint16_t (*getPC)(t_CPU *cpu);
    void     (*setPC)(t_CPU *cpu, uint16_t pc);
    uint8_t  (*getFlags)(t_CPU *cpu);
    // Compact single-line register snapshot for the real-time trace, e.g.
    // "AF=0102 BC=0304 DE=0506 HL=0708 SP=FFFE" or "A=01 X=02 Y=03 S=FD P=20".
    void     (*regsOneLine)(t_CPU *cpu, char *buf, int bufLen);

    // --- Instruction encoding ----------------------------------------------
    // Disassemble one instruction, returning its length in bytes.
    int  (*disasmOne)(t_CPU *cpu, uint16_t addr, t_CpuDisRead rd, char *buf, int bufLen);
    const char *(*mnemonicDesc)(const char *mnem);   // optional: one-line mnemonic description
                                                     // for learners (NULL = none; see 'disdesc').
    // Assemble one source line, returning the byte count or -1.
    int  (*asmOneLine)(const char *line, uint8_t *out, uint16_t curAddr);
    // Length of the instruction whose first bytes are given (up to 4 are always supplied).
    int  (*instrLen)(const uint8_t *bytes);
    // True if the instruction transfers control to a subroutine and will return to the following
    // address — i.e. 'next' can step over it by breaking on the return.
    bool (*isCall)(const uint8_t *bytes);

    // --- Bus operations -----------------------------------------------------
    uint8_t (*readPhysicalMem)(t_CPU *cpu, uint16_t addr);
    bool    (*writePhysicalMem)(t_CPU *cpu, uint16_t addr, uint8_t data);
    uint8_t (*fetchPhysicalMem)(t_CPU *cpu, uint16_t addr);
    uint8_t (*readPhysicalIO)(t_CPU *cpu, uint16_t addr);              // NULL when !hasIoSpace
    bool    (*writePhysicalIO)(t_CPU *cpu, uint16_t addr, uint8_t data);// NULL when !hasIoSpace

    // Keep host DRAM alive during a long operation performed while the CPU is held. On the Z80 this
    // runs a refresh cycle; machines whose DRAM is refreshed by the video circuitry supply a no-op.
    void (*refreshDRAM)(t_CPU *cpu);

    // Reset the host. resetHardware = true drives the pin now (caller must own the bus);
    // false flags it for the emulation core to perform at its next instruction boundary.
    void (*forceHostReset)(t_CPU *cpu, bool resetHardware);

    unsigned resetPin;              // GPIO carrying the host reset line, for the bus diagnostics.
} t_CpuOps;

// The single instance for this build.
extern const t_CpuOps *cpuOps;

#endif // CPU_H
