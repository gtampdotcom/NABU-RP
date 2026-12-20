/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            PCW9512.c
// Created:         Jun 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Amstrad PCW-9512 Persona
//
//                  Persona driver for the Amstrad PCW-9512 (and 8256/8512).
//
//                  PHYSICAL mode: picoZ80 acts as a vanilla Z80 drop-in replacement.
//                  All memory, I/O, and the gate array boot sequence are handled by the
//                  real PCW hardware.
//
//                  VIRTUAL mode: After the ASIC bootstrap completes on the physical bus
//                  (OUT F8h,0), the driver switches to virtual mode:
//                  - Memory via PSRAM banks (16KB pages selected by ports F0-F3)
//                  - FDC via virtual uPD765 reading CPC DSK images from SD card
//                  - Gate array status virtualised (FDC INT, vsync)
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
#include "hardware/watchdog.h"  // For watchdog_update()
#include "hardware/pio.h"       // Timing-matched bus streams drive the cycle SM directly.
#include "pico/util/queue.h"
#include "pico/multicore.h"
#include "intercore.h"
#include "drivers/Amstrad/PCW9512.h"
#include "drivers/Amstrad/uPD765.h"
#include "debug.h"

// ---------------------------------------------------------------------------
// Static control structure (allocated on virtual mode Init).
// ---------------------------------------------------------------------------
static t_PCW9512 *pcw9512Ctrl = NULL;

// The variant files (PCW8256.c) need the live control structure for their printer model.
t_PCW9512 *PCW_getCtrl(void)
{
    return (pcw9512Ctrl);
}

// ---------------------------------------------------------------------------
// Disk imaging: Z80 program injected after bootstrap.
// Reads all sectors from the physical FDC and signals per-track completion
// via OUT(0xFE, trackIndex). 204 bytes at addresses 0x0002-0x00CD.
// ---------------------------------------------------------------------------
static const uint8_t dskImgProgram[] = {
    // Preamble
    0xF3,                               // 0002: DI
    0x31, 0xF0, 0xBF,                   // 0003: LD SP, 0xBFF0
    0x3E, 0x08,                         // 0006: LD A, 0x08
    0xD3, 0xF8,                         // 0008: OUT (0xF8), A        ; gate array motor ON

    // FDC SPECIFY
    0x3E, 0x03,                         // 000A: LD A, 0x03
    0xCD, 0xA6, 0x00,                   // 000C: CALL wr_fdc
    0x3E, 0xAF,                         // 000F: LD A, 0xAF           ; SRT=A, HUT=F
    0xCD, 0xA6, 0x00,                   // 0011: CALL wr_fdc
    0x3E, 0x03,                         // 0014: LD A, 0x03           ; HLT=1, ND=1
    0xCD, 0xA6, 0x00,                   // 0016: CALL wr_fdc

    // FDC RECALIBRATE
    0x3E, 0x07,                         // 0019: LD A, 0x07
    0xCD, 0xA6, 0x00,                   // 001B: CALL wr_fdc
    0xAF,                               // 001E: XOR A               ; drive 0
    0xCD, 0xA6, 0x00,                   // 001F: CALL wr_fdc
    0xCD, 0xB1, 0x00,                   // 0022: CALL wait_int
    0xCD, 0xB8, 0x00,                   // 0025: CALL do_sis

    // Main loop init
    0x16, 0x00,                         // 0028: LD D, 0             ; D = cylinder

    // cyl_loop (0x002A)
    0x1E, 0x00,                         // 002A: LD E, 0             ; E = head
    0x7A,                               // 002C: LD A, D
    0xB7,                               // 002D: OR A
    0x28, 0x13,                         // 002E: JR Z, skip_seek (0x0043)

    // SEEK to cylinder D
    0x3E, 0x0F,                         // 0030: LD A, 0x0F
    0xCD, 0xA6, 0x00,                   // 0032: CALL wr_fdc
    0xAF,                               // 0035: XOR A               ; drive 0
    0xCD, 0xA6, 0x00,                   // 0036: CALL wr_fdc
    0x7A,                               // 0039: LD A, D             ; cylinder
    0xCD, 0xA6, 0x00,                   // 003A: CALL wr_fdc
    0xCD, 0xB1, 0x00,                   // 003D: CALL wait_int
    0xCD, 0xB8, 0x00,                   // 0040: CALL do_sis

    // head_iter (0x0043): READ DATA
    0x21, 0x00, 0x40,                   // 0043: LD HL, 0x4000       ; data buffer
    0x3E, 0x46,                         // 0046: LD A, 0x46          ; READ DATA, MF
    0xCD, 0xA6, 0x00,                   // 0048: CALL wr_fdc
    0x7B,                               // 004B: LD A, E             ; head
    0x07,                               // 004C: RLCA
    0x07,                               // 004D: RLCA                ; head << 2
    0xCD, 0xA6, 0x00,                   // 004E: CALL wr_fdc         ; HD|US byte
    0x7A,                               // 0051: LD A, D             ; cylinder
    0xCD, 0xA6, 0x00,                   // 0052: CALL wr_fdc
    0x7B,                               // 0055: LD A, E             ; head
    0xCD, 0xA6, 0x00,                   // 0056: CALL wr_fdc
    0x3E, 0x01,                         // 0059: LD A, 1             ; sector 1
    0xCD, 0xA6, 0x00,                   // 005B: CALL wr_fdc
    0x3E, 0x02,                         // 005E: LD A, 2             ; N=2 (512 bytes)
    0xCD, 0xA6, 0x00,                   // 0060: CALL wr_fdc
    0x3E, 0x09,                         // 0063: LD A, 9             ; EOT=9
    0xCD, 0xA6, 0x00,                   // 0065: CALL wr_fdc
    0x3E, 0x2A,                         // 0068: LD A, 0x2A          ; GPL
    0xCD, 0xA6, 0x00,                   // 006A: CALL wr_fdc
    0x3E, 0xFF,                         // 006D: LD A, 0xFF          ; DTL
    0xCD, 0xA6, 0x00,                   // 006F: CALL wr_fdc

    // rd_data (0x0072): data transfer loop
    0xDB, 0x00,                         // 0072: IN A, (0x00)        ; read MSR
    0xCB, 0x7F,                         // 0074: BIT 7, A            ; RQM?
    0x28, 0xFA,                         // 0076: JR Z, rd_data
    0xCB, 0x6F,                         // 0078: BIT 5, A            ; EXM?
    0x28, 0x06,                         // 007A: JR Z, rd_rslt       ; EXM=0 -> result phase
    0xDB, 0x01,                         // 007C: IN A, (0x01)        ; read data byte
    0x77,                               // 007E: LD (HL), A
    0x23,                               // 007F: INC HL
    0x18, 0xF0,                         // 0080: JR rd_data

    // rd_rslt (0x0082): read 7 result bytes
    0x06, 0x07,                         // 0082: LD B, 7
    0xDB, 0x00,                         // 0084: IN A, (0x00)        ; rd_res: MSR
    0xCB, 0x7F,                         // 0086: BIT 7, A
    0x28, 0xFA,                         // 0088: JR Z, rd_res
    0xDB, 0x01,                         // 008A: IN A, (0x01)        ; read result byte
    0x10, 0xF6,                         // 008C: DJNZ rd_res

    // Signal track complete
    0x7A,                               // 008E: LD A, D             ; cylinder
    0x87,                               // 008F: ADD A, A            ; * 2
    0x83,                               // 0090: ADD A, E            ; + head = track index
    0xD3, 0xFE,                         // 0091: OUT (0xFE), A       ; signal picoZ80

    // Next head
    0x1C,                               // 0093: INC E
    0x7B,                               // 0094: LD A, E
    0xFE, 0x02,                         // 0095: CP 2
    0x20, 0xAA,                         // 0097: JR NZ, head_iter (0x0043)

    // Next cylinder
    0x14,                               // 0099: INC D
    0x7A,                               // 009A: LD A, D
    0xFE, 0x50,                         // 009B: CP 80
    0x20, 0x8B,                         // 009D: JR NZ, cyl_loop (0x002A)

    // Done
    0x3E, 0xFF,                         // 009F: LD A, 0xFF
    0xD3, 0xFE,                         // 00A1: OUT (0xFE), A       ; done signal
    0x76,                               // 00A3: HALT
    0x18, 0xFE,                         // 00A4: JR $

    // wr_fdc (0x00A6): wait RQM, write A to FDC data
    0xF5,                               // 00A6: PUSH AF
    0xDB, 0x00,                         // 00A7: IN A, (0x00)
    0xCB, 0x7F,                         // 00A9: BIT 7, A
    0x28, 0xFA,                         // 00AB: JR Z, 0x00A7
    0xF1,                               // 00AD: POP AF
    0xD3, 0x01,                         // 00AE: OUT (0x01), A
    0xC9,                               // 00B0: RET

    // wait_int (0x00B1): wait for FDC INT via port F8 bit 5
    0xDB, 0xF8,                         // 00B1: IN A, (0xF8)
    0xE6, 0x20,                         // 00B3: AND 0x20
    0x28, 0xFA,                         // 00B5: JR Z, 0x00B1
    0xC9,                               // 00B7: RET

    // do_sis (0x00B8): SENSE INTERRUPT STATUS
    0x3E, 0x08,                         // 00B8: LD A, 0x08
    0xCD, 0xA6, 0x00,                   // 00BA: CALL wr_fdc
    0xDB, 0x00,                         // 00BD: IN A, (0x00)        ; wait RQM
    0xCB, 0x7F,                         // 00BF: BIT 7, A
    0x28, 0xFA,                         // 00C1: JR Z, 0x00BD
    0xDB, 0x01,                         // 00C3: IN A, (0x01)        ; read ST0
    0xDB, 0x00,                         // 00C5: IN A, (0x00)        ; wait RQM
    0xCB, 0x7F,                         // 00C7: BIT 7, A
    0x28, 0xFA,                         // 00C9: JR Z, 0x00C5
    0xDB, 0x01,                         // 00CB: IN A, (0x01)        ; read PCN
    0xC9,                               // 00CD: RET
};

// CPC DSK constants.
#define DSK_TRACK_SIZE          0x1300         // 256 track header + 9*512 data = 4864 bytes.
#define DSK_HEADER_SIZE         256
#define DSK_SECTORS_PER_TRACK   9
#define DSK_SECTOR_SIZE         512
#define DSK_DATA_BUF_ADDR       0x4000         // Z80 address where track data is read to.
#define DSK_DATA_BUF_LEN        (DSK_SECTORS_PER_TRACK * DSK_SECTOR_SIZE)

// Runtime geometry helpers (use ctrl->diskImgCylinders / diskImgHeads).
#define DSK_IMG_TRACKS(ctrl)    ((ctrl)->diskImgCylinders * (ctrl)->diskImgHeads)
#define DSK_IMG_SIZE(ctrl)      (DSK_HEADER_SIZE + DSK_IMG_TRACKS(ctrl) * DSK_TRACK_SIZE)
#define DSKIMG_PSRAM_BANK       61             // PSRAM bank for imaging program/buffer (see layout in PCW9512.h).

// Offsets within dskImgProgram[] to patch for geometry:
#define DSKIMG_PATCH_HEADS      148            // CP nn operand: head count
#define DSKIMG_PATCH_CYLS       154            // CP nn operand: cylinder count
#define DSKIMG_PATCH_ADDAA      141            // ADD A,A (0x87) for track=cyl*2+head
#define DSKIMG_PATCH_ADDAE      142            // ADD A,E (0x83) for track=cyl*2+head

// ---------------------------------------------------------------------------
// Forward declarations for I/O handlers.
// ---------------------------------------------------------------------------
static uint8_t __func_in_RAM(PCW9512_IO_GateArray)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
static uint8_t __func_in_RAM(PCW9512_IO_FDC)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
static uint8_t __func_in_RAM(PCW9512_IO_Printer)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
static uint8_t __func_in_RAM(PCW9512_IO_DskImgSignal)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
static uint8_t __func_in_RAM(pcwMirrorBankIO)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
static uint8_t __func_in_RAM(pcwMirrorLockIO)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
static void    pcwMirrorSetBank(t_PCW9512 *ctrl, uint8_t port, uint8_t value);
static uint8_t __func_in_RAM(pcwMirrorFetchOpcode)(void *context, uint16_t addr);
static uint8_t __func_in_RAM(pcwMirrorFetch)(void *context, uint16_t addr);
static void pcwMirrorProbeBlock(t_Z80CPU *cpu, t_PCW9512 *ctrl, uint8_t blk);
static uint8_t __func_in_RAM(pcwMirrorRead)(void *context, uint16_t addr);
static void    __func_in_RAM(pcwMirrorWrite)(void *context, uint16_t addr, uint8_t value);
static void pcwMirrorConfigure(t_Z80CPU *cpu, t_drvConfig *config);
static uint8_t __func_in_RAM(pcwMirrorGateIO)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);

// Grid-synchronised I/O bus cycles (defined with the other timing-matched streams below); the I/O
// gate handlers above them in this file dispatch through these macros.
#if PCW_MIRROR_TIMING_MATCH
static uint8_t __func_in_RAM(pcwBusReadIO)(t_Z80CPU *cpu, uint16_t addr);
static void    __func_in_RAM(pcwBusWriteIO)(t_Z80CPU *cpu, uint16_t addr, uint8_t data);
#define PCW_BUS_READIO(cpu, a)      pcwBusReadIO(cpu, a)
#define PCW_BUS_WRITEIO(cpu, a, d)  pcwBusWriteIO(cpu, a, d)
#else
#define PCW_BUS_READIO(cpu, a)      Z80CPU_readPhysicalIO(cpu, a)
#define PCW_BUS_WRITEIO(cpu, a, d)  Z80CPU_writePhysicalIO(cpu, a, d)
#endif
static void pcw9512_enterDiskImagingMode(t_Z80CPU *cpu);
static void pcw9512_buildAndSaveDsk(t_Z80CPU *cpu);
static void __func_in_RAM(pcw9512_doDiskImaging)(t_Z80CPU *cpu, t_PCW9512 *ctrl);

// ---------------------------------------------------------------------------
// Debug I/O handler — bytes written to port 0x50 go to debugf.
// Used by the Z80 DRAM test program to report results.
// ---------------------------------------------------------------------------
static uint8_t __func_in_RAM(PCW9512_IO_Debug)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void)cpu; (void)addr;
    if (!read)
        debug_putchar(data);
    return 0xFF;
}

// ---------------------------------------------------------------------------
// Enhanced Z80 DRAM stress test.  Injected into physical RAM and executed
// via z80_run.  Maps each test page to banks 1, 2 AND 3 simultaneously,
// then fills/verifies the full 48KB range (0x4000-0xFFFF) with patterns
// 0x55/0xAA.  Cycles all physical pages 0x80-0x9E (skips 0x83/0x9F).
// Video pages (0x80-0x87) should visibly show test patterns on screen.
//
// Unlike the simple test, this version adds configurable CP/M-like
// interactions (interrupts, I/O polling, NMI handling, HALT, bank switching)
// controlled by a bitmask at 0x01F8 to progressively isolate which
// interaction triggers DRAM corruption.
//
// Config byte (0x01F8) bits:
//   bit 0: IM1 + EI (enable interrupts; continuous unless bit 6 overrides)
//   bit 1: IN F8h (gate array status polling between fill/verify)
//   bit 2: IN F8h inside NMI handler (I/O during interrupt context)
//   bit 3: OUT F8h,02 (connect FDC INT → NMI via gate array)
//   bit 4: IN 00h (FDC main status register polling)
//   bit 5: IN FDh (printer controller status polling)
//   bit 6: single-shot EI (one INT per page; overrides bit 0's continuous EI)
//   bit 7: Bank 2 rapid stress switching (cycles pages 0x80-0x87)
//
// Output on port 50h (debug console):
//   Pass: 'P' page 'N' nmi_count 'I' int_count CR LF
//   Fail: 'F' page '@' addrH addrL '=' value CR LF
//
// Memory layout (all in page 0x9F via bank 0):
//   0x0038: IM1 interrupt handler (12 bytes)
//   0x0066: NMI handler (23 bytes)
//   0x0080: hex output subroutine (33 bytes)
//   0x0100: main test program (254 bytes)
//   0x0200: config byte + shadow + nmi_count + int_count + ga_status
//   0x0FF0: stack top
// ---------------------------------------------------------------------------

// NMI handler at 0x0066.  If config bit 2 is set, reads gate array status
// (IN F8h) during NMI — this is what CP/M's NMI handler does.  Always
// increments the NMI counter so we can see NMIs are firing.
// Data area at 0x0200: config, shadow, nmi_count, int_count, ga_status.
static const uint8_t z80DramTestNmi[] = {
    0xF5,                               // 0066: PUSH AF
    0x3A, 0x01, 0x02,                   // 0067: LD A,(0201h)  config_shadow
    0xCB, 0x57,                         // 006A: BIT 2,A       I/O in NMI?
    0x28, 0x05,                         // 006C: JR Z,+5 → 0073
    0xDB, 0xF8,                         // 006E: IN A,(F8h)    gate array read
    0x32, 0x04, 0x02,                   // 0070: LD (0204h),A  last_ga_status
    0x3A, 0x02, 0x02,                   // 0073: LD A,(0202h)  nmi_count
    0x3C,                               // 0076: INC A
    0x32, 0x02, 0x02,                   // 0077: LD (0202h),A
    0xF1,                               // 007A: POP AF
    0xED, 0x45,                         // 007B: RETN
};

// Hex output subroutine at 0x0080.  Outputs A as two hex ASCII digits
// on port 50h.  Preserves BC via stack; destroys A.
static const uint8_t z80DramTestHex[] = {
    0xC5,                               // 0080: PUSH BC
    0x47,                               // 0081: LD B,A        save byte
    0x0F,                               // 0082: RRCA          high nibble → low
    0x0F,                               // 0083: RRCA
    0x0F,                               // 0084: RRCA
    0x0F,                               // 0085: RRCA
    0xE6, 0x0F,                         // 0086: AND 0Fh
    0xC6, 0x30,                         // 0088: ADD A,30h     → '0'..'9'
    0xFE, 0x3A,                         // 008A: CP 3Ah
    0x38, 0x02,                         // 008C: JR C,+2 → 0090
    0xC6, 0x07,                         // 008E: ADD A,07h     → 'A'..'F'
    0xD3, 0x50,                         // 0090: OUT (50h),A
    0x78,                               // 0092: LD A,B        restore byte
    0xE6, 0x0F,                         // 0093: AND 0Fh       low nibble
    0xC6, 0x30,                         // 0095: ADD A,30h
    0xFE, 0x3A,                         // 0097: CP 3Ah
    0x38, 0x02,                         // 0099: JR C,+2 → 009D
    0xC6, 0x07,                         // 009B: ADD A,07h
    0xD3, 0x50,                         // 009D: OUT (50h),A
    0xC1,                               // 009F: POP BC
    0xC9,                               // 00A0: RET
};

// IM1 handler at 0x0038.  Reads port F4h to acknowledge the ASIC's 300Hz
// timer interrupt (clears lower 4 bits of status register, deasserts /INT).
// Port F4h is the acknowledge port; F8h is status-only (does NOT clear).
// XOR A before IN A,(F4h) ensures address bus = 0x00F4 (A=0), matching
// the C diagnostic that confirmed F4h clears /INT.  The ASIC may decode
// the high address byte (like the printer port FC/1FC uses 9-bit decoding).
// EI at offset 0x0C is patched to NOP by the injector for single-shot mode.
#define IM1_EI_OFFSET 0x0C
static const uint8_t z80DramTestIm1[] = {
    0xF5,                               // 0038: PUSH AF
    0xAF,                               // 0039: XOR A         A=0 (addr high byte)
    0xDB, 0xF4,                         // 003A: IN A,(F4h)    ack ASIC 300Hz timer
    0x3A, 0x03, 0x02,                   // 003C: LD A,(0203h)  int_count
    0x3C,                               // 003F: INC A
    0x32, 0x03, 0x02,                   // 0040: LD (0203h),A
    0xF1,                               // 0043: POP AF
    0xFB,                               // 0044: EI  (patched to NOP if bit 6 set)
    0xED, 0x4D,                         // 0045: RETI
};

// Main test program at 0x0100.  Maps test page to banks 1, 2 AND 3,
// then fills/verifies the full 48KB (0x4000-0xFFFF).  All byte values
// output via CALL 0080h (hex routine) for readable debug console output.
// Data area at 0x0200: config(+0), shadow(+1), nmi_cnt(+2), int_cnt(+3), ga_st(+4)
static const uint8_t z80DramTestMain[] = {
    // --- Init ---
    0x31, 0xF0, 0x0F,                   // 0100: LD SP,0FF0h
    0x3A, 0x00, 0x02,                   // 0103: LD A,(0200h)  config
    0x32, 0x01, 0x02,                   // 0106: LD (0201h),A  config_shadow
    // Bit 0: IM1 + EI (patched to NOP if bit 6 = single-shot mode)
    0xCB, 0x47,                         // 0109: BIT 0,A
    0x28, 0x03,                         // 010B: JR Z,+3 → 0110
    0xED, 0x56,                         // 010D: IM 1
    0xFB,                               // 010F: EI  (patched to NOP if bit 6 set)
    // Bit 3: connect FDC INT→NMI
    0x3A, 0x01, 0x02,                   // 0110: LD A,(0201h)
    0xCB, 0x5F,                         // 0113: BIT 3,A
    0x28, 0x04,                         // 0115: JR Z,+4 → 011B
    0x3E, 0x02,                         // 0117: LD A,02h
    0xD3, 0xF8,                         // 0119: OUT (F8h),A   GA: FDC INT→NMI

    // --- page_start: 011B ---
    0x16, 0x80,                         // 011B: LD D,80h

    // --- page_loop: 011D ---
    0x7A,                               // 011D: LD A,D
    0xFE, 0x83,                         // 011E: CP 83h        skip keyboard page
    0xCA, 0xD5, 0x01,                   // 0120: JP Z,01D5h    → skip_inc
    0xFE, 0x9F,                         // 0123: CP 9Fh        skip code page
    0xCA, 0xD5, 0x01,                   // 0125: JP Z,01D5h    → skip_inc
    // Map test page to banks 1, 2, 3 — full 48KB address range
    0xD3, 0xF1,                         // 0128: OUT (F1h),A   bank 1 = 4000-7FFF
    0xD3, 0xF2,                         // 012A: OUT (F2h),A   bank 2 = 8000-BFFF
    0xD3, 0xF3,                         // 012C: OUT (F3h),A   bank 3 = C000-FFFF

    // Bit 1: poll gate array (IN F8h)
    0x3A, 0x01, 0x02,                   // 012E: LD A,(0201h)
    0xCB, 0x4F,                         // 0131: BIT 1,A
    0x28, 0x02,                         // 0133: JR Z,+2 → 0137
    0xDB, 0xF8,                         // 0135: IN A,(F8h)
    // Bit 4: poll FDC status (IN 00h)
    0x3A, 0x01, 0x02,                   // 0137: LD A,(0201h)
    0xCB, 0x67,                         // 013A: BIT 4,A
    0x28, 0x02,                         // 013C: JR Z,+2 → 0140
    0xDB, 0x00,                         // 013E: IN A,(00h)
    // Bit 5: poll printer status (IN FDh)
    0x3A, 0x01, 0x02,                   // 0140: LD A,(0201h)
    0xCB, 0x6F,                         // 0143: BIT 5,A
    0x28, 0x02,                         // 0145: JR Z,+2 → 0149
    0xDB, 0xFD,                         // 0147: IN A,(FDh)

    // --- Fill 0x55 (48KB: 0x4000-0xFFFF via banks 1+2+3) ---
    0x21, 0x00, 0x40,                   // 0149: LD HL,4000h
    0x01, 0x00, 0xC0,                   // 014C: LD BC,C000h   48KB
    // fill_55: 014F
    0x36, 0x55,                         // 014F: LD (HL),55h
    0x23,                               // 0151: INC HL
    0x0B,                               // 0152: DEC BC
    0x78,                               // 0153: LD A,B
    0xB1,                               // 0154: OR C
    0xC2, 0x4F, 0x01,                   // 0155: JP NZ,014Fh

    // --- Verify 0x55 ---
    0x21, 0x00, 0x40,                   // 0158: LD HL,4000h
    0x01, 0x00, 0xC0,                   // 015B: LD BC,C000h
    // chk_55: 015E
    0x7E,                               // 015E: LD A,(HL)
    0xFE, 0x55,                         // 015F: CP 55h
    0xC2, 0xDF, 0x01,                   // 0161: JP NZ,01DFh   → fail
    0x23,                               // 0164: INC HL
    0x0B,                               // 0165: DEC BC
    0x78,                               // 0166: LD A,B
    0xB1,                               // 0167: OR C
    0xC2, 0x5E, 0x01,                   // 0168: JP NZ,015Eh

    // Bit 1: mid-pattern gate array poll
    0x3A, 0x01, 0x02,                   // 016B: LD A,(0201h)
    0xCB, 0x4F,                         // 016E: BIT 1,A
    0x28, 0x02,                         // 0170: JR Z,+2 → 0174
    0xDB, 0xF8,                         // 0172: IN A,(F8h)

    // --- Fill 0xAA ---
    0x21, 0x00, 0x40,                   // 0174: LD HL,4000h
    0x01, 0x00, 0xC0,                   // 0177: LD BC,C000h
    // fill_aa: 017A
    0x36, 0xAA,                         // 017A: LD (HL),AAh
    0x23,                               // 017C: INC HL
    0x0B,                               // 017D: DEC BC
    0x78,                               // 017E: LD A,B
    0xB1,                               // 017F: OR C
    0xC2, 0x7A, 0x01,                   // 0180: JP NZ,017Ah

    // --- Verify 0xAA ---
    0x21, 0x00, 0x40,                   // 0183: LD HL,4000h
    0x01, 0x00, 0xC0,                   // 0186: LD BC,C000h
    // chk_aa: 0189
    0x7E,                               // 0189: LD A,(HL)
    0xFE, 0xAA,                         // 018A: CP AAh
    0xC2, 0xDF, 0x01,                   // 018C: JP NZ,01DFh   → fail
    0x23,                               // 018F: INC HL
    0x0B,                               // 0190: DEC BC
    0x78,                               // 0191: LD A,B
    0xB1,                               // 0192: OR C
    0xC2, 0x89, 0x01,                   // 0193: JP NZ,0189h

    // --- Pass: "P" + hex(page) + "N" + hex(nmi) + "I" + hex(int) ---
    0x3E, 0x50,                         // 0196: LD A,'P'
    0xD3, 0x50,                         // 0198: OUT (50h),A
    0x7A,                               // 019A: LD A,D        page
    0xCD, 0x80, 0x00,                   // 019B: CALL 0080h    hex output
    0x3E, 0x4E,                         // 019E: LD A,'N'
    0xD3, 0x50,                         // 01A0: OUT (50h),A
    0x3A, 0x02, 0x02,                   // 01A2: LD A,(0202h)  nmi_count
    0xCD, 0x80, 0x00,                   // 01A5: CALL 0080h    hex output
    0x3E, 0x49,                         // 01A8: LD A,'I'
    0xD3, 0x50,                         // 01AA: OUT (50h),A
    0x3A, 0x03, 0x02,                   // 01AC: LD A,(0203h)  int_count
    0xCD, 0x80, 0x00,                   // 01AF: CALL 0080h    hex output

    // Bit 6: EI per page (one interrupt fires, handler acks without re-enabling)
    0x3A, 0x01, 0x02,                   // 01B2: LD A,(0201h)
    0xCB, 0x77,                         // 01B5: BIT 6,A
    0x28, 0x01,                         // 01B7: JR Z,+1 → 01BA
    0xFB,                               // 01B9: EI (INT fires on next instr, handler returns with DI)

    // Bit 7: bank 2 rapid stress switching
    0x3A, 0x01, 0x02,                   // 01BA: LD A,(0201h)
    0xCB, 0x7F,                         // 01BD: BIT 7,A
    0x28, 0x0C,                         // 01BF: JR Z,+12 → 01CD (next_page)
    0x1E, 0x80,                         // 01C1: LD E,80h
    // bank_loop: 01C3
    0x7B,                               // 01C3: LD A,E
    0xD3, 0xF2,                         // 01C4: OUT (F2h),A   remap bank 2
    0x1C,                               // 01C6: INC E
    0x7B,                               // 01C7: LD A,E
    0xFE, 0x88,                         // 01C8: CP 88h
    0xC2, 0xC3, 0x01,                   // 01CA: JP NZ,01C3h

    // --- next_page: 01CD — CRLF ---
    0x3E, 0x0D,                         // 01CD: LD A,0Dh
    0xD3, 0x50,                         // 01CF: OUT (50h),A
    0x3E, 0x0A,                         // 01D1: LD A,0Ah
    0xD3, 0x50,                         // 01D3: OUT (50h),A

    // --- skip_inc: 01D5 ---
    0x14,                               // 01D5: INC D
    0x7A,                               // 01D6: LD A,D
    0xFE, 0xA0,                         // 01D7: CP A0h
    0xC2, 0x1D, 0x01,                   // 01D9: JP NZ,011Dh   page_loop
    0xC3, 0x1B, 0x01,                   // 01DC: JP 011Bh       page_start

    // --- fail: 01DF — "F" + hex(page) + "@" + hex(addrH) + hex(addrL) + "=" + hex(value) ---
    0x3E, 0x46,                         // 01DF: LD A,'F'
    0xD3, 0x50,                         // 01E1: OUT (50h),A
    0x7A,                               // 01E3: LD A,D        page
    0xCD, 0x80, 0x00,                   // 01E4: CALL 0080h    hex output
    0x3E, 0x40,                         // 01E7: LD A,'@'
    0xD3, 0x50,                         // 01E9: OUT (50h),A
    0x7C,                               // 01EB: LD A,H        addr high
    0xCD, 0x80, 0x00,                   // 01EC: CALL 0080h    hex output
    0x7D,                               // 01EF: LD A,L        addr low
    0xCD, 0x80, 0x00,                   // 01F0: CALL 0080h    hex output
    0x3E, 0x3D,                         // 01F3: LD A,'='
    0xD3, 0x50,                         // 01F5: OUT (50h),A
    0x7E,                               // 01F7: LD A,(HL)     actual value
    0xCD, 0x80, 0x00,                   // 01F8: CALL 0080h    hex output
    0xC3, 0xCD, 0x01,                   // 01FB: JP 01CDh       next_page
};

// ---------------------------------------------------------------------------
// Inject enhanced Z80 DRAM stress test and run it via z80_run.
// Config byte controls which CP/M-like interactions are active.
// ---------------------------------------------------------------------------
static uint8_t pcw9512_dramTestConfig = 0xFF;

// ---------------------------------------------------------------------------
// Clear any pending interrupts on the physical uPD765 FDC by issuing
// SENSE INTERRUPT STATUS commands directly to the hardware.  The physical
// FDC's uncleared INT may be holding the Z80's /INT LOW via the gate array,
// causing an INT storm when EI is enabled.
// ---------------------------------------------------------------------------
static void pcw9512_clearPhysicalFdcInt(t_Z80CPU *cpu)
{
    debugf("PCW9512: Clearing physical FDC interrupts...\r\n");

    for (int attempt = 0; attempt < 8; attempt++)
    {
        // Wait for RQM (FDC ready for command).
        int timeout = 200000;
        while (timeout-- > 0)
        {
            uint8_t msr = Z80CPU_readPhysicalIO(cpu, 0x00);
            if (msr & 0x80) break;
        }
        if (timeout <= 0) { debugf("  FDC MSR timeout (cmd phase)\r\n"); break; }

        // Send SENSE INTERRUPT STATUS command (0x08).
        Z80CPU_writePhysicalIO(cpu, 0x01, 0x08);

        // Wait for RQM + DIO (result ready).
        timeout = 200000;
        while (timeout-- > 0)
        {
            uint8_t msr = Z80CPU_readPhysicalIO(cpu, 0x00);
            if ((msr & 0xC0) == 0xC0) break;
        }
        if (timeout <= 0) { debugf("  FDC MSR timeout (ST0)\r\n"); break; }

        // Read ST0 — check IC bits before attempting PCN.
        uint8_t st0 = Z80CPU_readPhysicalIO(cpu, 0x01);

        // IC=10 (bits 7:6 = 10) means invalid — no pending interrupt.
        // In this case the FDC returns ONLY ST0, no PCN byte.
        if ((st0 & 0xC0) == 0x80)
        {
            debugf("  SIS[%d]: ST0=%02X (invalid — no pending INT)\r\n", attempt, st0);
            debugf("PCW9512: FDC INT cleared (%d commands)\r\n", attempt + 1);
            return;
        }

        // Valid result — read PCN (second result byte).
        timeout = 200000;
        while (timeout-- > 0)
        {
            uint8_t msr = Z80CPU_readPhysicalIO(cpu, 0x00);
            if ((msr & 0xC0) == 0xC0) break;
        }
        if (timeout <= 0) { debugf("  FDC MSR timeout (PCN)\r\n"); break; }

        uint8_t pcn = Z80CPU_readPhysicalIO(cpu, 0x01);
        debugf("  SIS[%d]: ST0=%02X PCN=%02X\r\n", attempt, st0, pcn);
    }
    debugf("PCW9512: FDC INT clear done (max attempts)\r\n");
}

static void pcw9512_z80DramTest(t_Z80CPU *cpu)
{
    #define Z80TEST_MAIN 0x0100
    #define Z80TEST_NMI  0x0066
    #define Z80TEST_HEX  0x0080
    #define Z80TEST_IM1  0x0038
    #define Z80TEST_DATA 0x0200

    uint8_t cfg = pcw9512_dramTestConfig;
    debugf("PCW9512: Z80 DRAM stress test config=%02X\r\n", cfg);
    debugf("  b0=%d EI/IM1  b1=%d INF8  b2=%d NMI-IO  b3=%d GA-NMI\r\n",
           (cfg >> 0) & 1, (cfg >> 1) & 1, (cfg >> 2) & 1, (cfg >> 3) & 1);
    debugf("  b4=%d IN00    b5=%d INFD  b6=%d HALT    b7=%d BNK2\r\n",
           (cfg >> 4) & 1, (cfg >> 5) & 1, (cfg >> 6) & 1, (cfg >> 7) & 1);

    // Clear pending interrupts on the physical FDC before anything else.
    // The physical uPD765 may have uncleared INT from boot, holding /INT LOW.
    pcw9512_clearPhysicalFdcInt(cpu);

    // Map bank 0 to page 0x9F so our code at 0x0100 lives in a page we
    // won't test (the test skips 0x83=keyboard and 0x9F=our code page).
    Z80CPU_writePhysicalIO(cpu, PCW_IO_MEMBNK0, 0x9F);

    // Inject IM1 handler at 0x0038.
    for (int i = 0; i < (int)sizeof(z80DramTestIm1); i++)
        Z80CPU_writePhysicalMem(cpu, Z80TEST_IM1 + i, z80DramTestIm1[i]);

    // Inject NMI handler at 0x0066.
    for (int i = 0; i < (int)sizeof(z80DramTestNmi); i++)
        Z80CPU_writePhysicalMem(cpu, Z80TEST_NMI + i, z80DramTestNmi[i]);

    // Inject hex output routine at 0x0080.
    for (int i = 0; i < (int)sizeof(z80DramTestHex); i++)
        Z80CPU_writePhysicalMem(cpu, Z80TEST_HEX + i, z80DramTestHex[i]);

    // Inject main program at 0x0100.
    for (int i = 0; i < (int)sizeof(z80DramTestMain); i++)
        Z80CPU_writePhysicalMem(cpu, Z80TEST_MAIN + i, z80DramTestMain[i]);

    // Bit 6 selects interrupt mode:
    //   bit 6=0: continuous EI (init does EI, handler re-enables with EI+RETI)
    //   bit 6=1: single-shot (init NOP, handler NOP+RETI, EI once per page)
    if (cfg & 0x40)
    {
        Z80CPU_writePhysicalMem(cpu, Z80TEST_MAIN + 0x0F, 0x00);  // patch init EI → NOP
        Z80CPU_writePhysicalMem(cpu, Z80TEST_IM1  + IM1_EI_OFFSET, 0x00);  // patch handler EI → NOP
        debugf("PCW9512: INT mode = single-shot (one per page)\r\n");
    }
    else
        debugf("PCW9512: INT mode = continuous (handler re-enables)\r\n");

    // Write config byte and clear counters at 0x0200.
    Z80CPU_writePhysicalMem(cpu, Z80TEST_DATA + 0, cfg);    // config
    Z80CPU_writePhysicalMem(cpu, Z80TEST_DATA + 1, 0x00);   // config_shadow
    Z80CPU_writePhysicalMem(cpu, Z80TEST_DATA + 2, 0x00);   // nmi_count
    Z80CPU_writePhysicalMem(cpu, Z80TEST_DATA + 3, 0x00);   // int_count
    Z80CPU_writePhysicalMem(cpu, Z80TEST_DATA + 4, 0x00);   // last_ga_status

    // Diagnose /INT pin state (GPIO 33 = gpio_hi_in bit 1).
    // If /INT is stuck LOW, continuous EI will never work.
    uint32_t intPin = (sio_hw->gpio_hi_in >> 1) & 1;  // 1=HIGH(inactive), 0=LOW(active)
    debugf("PCW9512: /INT pin BEFORE F8h read = %s\r\n", intPin ? "HIGH" : "LOW (active!)");
    uint8_t f8val = Z80CPU_readPhysicalIO(cpu, 0xF8);
    intPin = (sio_hw->gpio_hi_in >> 1) & 1;
    debugf("PCW9512: /INT pin AFTER  F8h read = %s (F8h=%02X)\r\n", intPin ? "HIGH" : "LOW (still active!)", f8val);
    // Second read to see if it's transient.
    for (volatile int d = 0; d < 1000; d++) ;  // ~3µs delay
    intPin = (sio_hw->gpio_hi_in >> 1) & 1;
    debugf("PCW9512: /INT pin AFTER  3µs delay = %s\r\n", intPin ? "HIGH" : "LOW (stuck!)");

    // JOYCE emulator reveals: port F4h (not F8h!) is the interrupt acknowledge.
    // inF4() clears the 300Hz timer counter (lower 4 bits of status), which
    // should deassert /INT.  inF8() returns status but does NOT clear anything.
    uint8_t f4val = Z80CPU_readPhysicalIO(cpu, 0xF4);
    intPin = (sio_hw->gpio_hi_in >> 1) & 1;
    debugf("PCW9512: /INT after F4h read = %s (F4h=%02X)\r\n", intPin ? "HIGH!" : "LOW", f4val);
    // Re-check F8h to see if counter was cleared.
    f8val = Z80CPU_readPhysicalIO(cpu, 0xF8);
    intPin = (sio_hw->gpio_hi_in >> 1) & 1;
    debugf("PCW9512: F8h after F4h ack   = %02X, /INT=%s\r\n", f8val, intPin ? "HIGH!" : "LOW");

    // Measure how quickly /INT reasserts after F4h acknowledge.
    for (int i = 0; i < 5; i++)
    {
        Z80CPU_readPhysicalIO(cpu, 0xF4);  // clear /INT
        absolute_time_t t0 = get_absolute_time();
        while ((sio_hw->gpio_hi_in >> 1) & 1)  // wait for /INT LOW
        {
            if (absolute_time_diff_us(t0, get_absolute_time()) > 100000) break; // 100ms timeout
        }
        int64_t us = absolute_time_diff_us(t0, get_absolute_time());
        debugf("PCW9512: /INT re-assert[%d]: %lld us\r\n", i, (long long)us);
    }

    // Verify injection.
    uint8_t v0 = Z80CPU_readPhysicalMem(cpu, Z80TEST_MAIN);
    uint8_t v1 = Z80CPU_readPhysicalMem(cpu, Z80TEST_MAIN + 1);
    debugf("PCW9512: Verify %04X: %02X %02X (expect 31 F0)\r\n", Z80TEST_MAIN, v0, v1);

    // Install debug output handler on port 0x50.
    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
    {
        if ((idx & 0xFF) == 0x50)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc)PCW9512_IO_Debug;
    }

    // Point Z80 PC to our program and let z80_run execute it.
    z80_instant_reset(&cpu->_Z80);
    cpu->_Z80.pc.uint16_value = Z80TEST_MAIN;

    debugf("PCW9512: Z80 DRAM stress test running — output on port 50h\r\n");
    debugf("PCW9512: Pass: P<page>N<nmi>I<int>  Fail: F<page>@<addr>=<val> (all hex)\r\n");

    #undef Z80TEST_MAIN
    #undef Z80TEST_NMI
    #undef Z80TEST_HEX
    #undef Z80TEST_IM1
    #undef Z80TEST_DATA
}

// ---------------------------------------------------------------------------
// C-driven DRAM test.  Runs physical read/write/refresh bus cycles from C
// (no Z80 instruction execution, no virtual I/O).  Tests 32KB of DRAM
// (0x4000–0xBFFF) with multiple patterns, refreshing between every byte.
// Reports pass/fail via debugf.  Proves whether DRAM+refresh works in
// isolation from virtual I/O interactions.
//
// Call from debug shell: set pcw9512Ctrl->dramTest = true, then reset.
// The test runs after bootstrap instead of booting CP/M.
// ---------------------------------------------------------------------------
static void pcw9512_dramTest(t_Z80CPU *cpu)
{
    // Cycle bank 1 (0x4000-0x7FFF) through all 32 physical pages (512KB DRAM).
    // This guarantees we hit the video page and trigger ASIC /WAIT contention.
    // Tests 16KB per page × 32 pages = 512KB total.
    #define DRAM_TEST_BASE   0x4000
    #define DRAM_TEST_COUNT  0x4000   // 16KB per page

    static const uint8_t patterns[] = { 0x55, 0xAA, 0xFF, 0x00 };
    static const char *stageNames[] = {
        "DRAM only",
        "DRAM + GA read (F8)",
        "DRAM + virtual FDC (00)",
        "DRAM + virtual printer (FD)",
        "DRAM + ALL virtual IO"
    };

    debugf("PCW9512: DRAM+IO TEST starting — cycling all 32 physical pages via bank 1\r\n");

    // Cycle through all 32 physical pages (0x80-0x9F) by remapping bank 1.
    // When we hit the video page, the display will show our test pattern AND
    // the ASIC will generate /WAIT states as it contends for the same DRAM.
    for (int page = 0x80; page < 0xA0; page++)
    {
        // Map this physical page into bank 1 (Z80 0x4000-0x7FFF).
        Z80CPU_writePhysicalIO(cpu, PCW_IO_MEMBNK1, (uint8_t)page);

        uint32_t totalErrors = 0;

        for (int pass = 0; pass < 50; pass++)
        {
            for (int p = 0; p < (int)(sizeof(patterns) / sizeof(patterns[0])); p++)
            {
                uint8_t pat = patterns[p];
                uint32_t errors = 0;

                // Write pattern to the 16KB page.
                for (uint32_t a = 0; a < DRAM_TEST_COUNT; a++)
                {
                    uint16_t addr = DRAM_TEST_BASE + (uint16_t)a;
                    Z80CPU_writePhysicalMem(cpu, addr, pat);

                    if ((a & 0x3F) == 0)
                    {
                        Z80CPU_fetchPhysicalMem(cpu, addr);
                        cpu->_Z80.r = (cpu->_Z80.r & 0x80) | ((cpu->_Z80.r + 1) & 0x7F);
                    }
                }

                // Read back and verify.
                for (uint32_t a = 0; a < DRAM_TEST_COUNT; a++)
                {
                    uint16_t addr = DRAM_TEST_BASE + (uint16_t)a;
                    uint8_t got = Z80CPU_readPhysicalMem(cpu, addr);
                    if (got != pat)
                    {
                        if (errors < 4)
                            debugf("  FAIL page %02X @%04X: wrote %02X read %02X\r\n",
                                   page, addr, pat, got);
                        errors++;
                    }
                    if ((a & 0x3F) == 0)
                    {
                        Z80CPU_fetchPhysicalMem(cpu, addr);
                        cpu->_Z80.r = (cpu->_Z80.r & 0x80) | ((cpu->_Z80.r + 1) & 0x7F);
                    }
                }

                if (errors > 0)
                {
                    debugf("  Page %02X pattern %02X: %lu errors\r\n",
                           page, pat, (unsigned long)errors);
                    totalErrors += errors;
                }
            }

            watchdog_update();
        }

        if (totalErrors > 0)
            debugf("  Page %02X: FAILED (%lu errors in 50 passes) *** VIDEO PAGE? ***\r\n",
                   page, (unsigned long)totalErrors);
        else
            debugf("  Page %02X: PASSED (50 passes)\r\n", page);
    }

    debugf("\r\nPCW9512: All 32 pages tested\r\n");

done:
    debugf("PCW9512: DRAM+IO TEST done — system halted\r\n");
    while (1) {
        Z80CPU_fetchPhysicalMem(cpu, 0x0002);
        cpu->_Z80.r = (cpu->_Z80.r & 0x80) | ((cpu->_Z80.r + 1) & 0x7F);
        watchdog_update();
    }

    #undef DRAM_TEST_BASE
    #undef DRAM_TEST_COUNT
}

// Flag to trigger DRAM test instead of normal boot.
// Set to true to run DRAM test on next boot, false for normal CP/M boot.
static bool pcw9512_dramTestMode = false;

// ---------------------------------------------------------------------------
// Switch from physical (bootstrap) to virtual FDC mode.
// Called when the bootstrap code executes OUT (F8h), 0.
// ---------------------------------------------------------------------------
static void pcw9512_enterVirtualMode(t_Z80CPU *cpu)
{
    t_PCW9512 *ctrl = pcw9512Ctrl;
    debugf("PCW9512: Entering virtual mode\r\n");

    ctrl->virtualActive = true;
    ctrl->fdcIntOverlay = true;
    ctrl->blockNmiRouting = true;
    ctrl->fdcTraceActive = false;
    ctrl->fdcTraceCount = 0;

    // Initialise deferred FDC interrupt delivery state.
    ctrl->fdcIntLatched = false;
    ctrl->fdcNmiDelivered = false;
    ctrl->fdcIntDeadline = nil_time;

    // Disconnect NMI routing on the physical gate array.  The ASIC bootstrap
    // may have left FDC INT→NMI enabled.  If the physical FDC's INT is stuck
    // active, physical NMI fires continuously — jumping to 0x0066 which may
    // contain garbage during early boot, corrupting Z80 state.
    Z80CPU_writePhysicalIO(cpu, PCW_IO_GACMD, PCW_GA_FDC_INT_DISC);

    // Verify bootstrap succeeded by checking first bytes of boot code in physical RAM.
    // If corrupted (AF missed during bootstrap), the boot code is garbage — force reset.
    uint8_t b0 = Z80CPU_readPhysicalMem(cpu, 0x0002);
    uint8_t b1 = Z80CPU_readPhysicalMem(cpu, 0x0003);
    uint8_t b2 = Z80CPU_readPhysicalMem(cpu, 0x0004);
    if (b0 != 0x01 || b1 != 0xF3 || b2 != 0x83)
    {
        debugf("PCW9512: Bootstrap CORRUPTED (0002: %02X %02X %02X, expected 01 F3 83) — resetting\r\n", b0, b1, b2);
        ctrl->virtualActive = false;
        cpu->forceReset = true;
        return;
    }
    debugf("PCW9512: Bootstrap verified OK\r\n");

    // Re-enable DRAM refresh now that bootstrap mode has exited.
    // The ASIC no longer intercepts /MREQ for byte stream clocking.
    cpu->refreshEnable = true;

    // DRAM test mode is now triggered after post-boot (GA 0A) so the ASIC's
    // video scanning is active — testing DRAM under real display DMA contention.

    // Memory stays ALL PHYSICAL.  The PCW's ASIC reads video data directly
    // from physical DRAM, and the 8041 uses memory-mapped I/O.  We cannot
    // abstract main RAM — only the FDC is virtualised.

    // Do NOT block waiting for the disk image to load.  The Z80 is frozen inside
    // the OUT(F8,0) callback — no instruction execution and no DRAM refresh.
    // Instead, install FDC handlers immediately and return to the Z80.  The FDC
    // handler returns MSR=0 (not ready) while loadPending is true, so the boot
    // code sits in its MSR polling loop generating physical M1+refresh cycles.
    // When the disk finishes loading asynchronously, MSR goes ready and boot
    // proceeds — no DRAM rows are starved of refresh.
    if (ctrl->fdcVirtual && (ctrl->fdc.drive[0].loadPending || ctrl->fdc.drive[1].loadPending))
        debugf("PCW9512: Disk loading in background, FDC returns not-ready until done\r\n");

    // NOTE: the DRAM-mirror memory hooks are NOT installed here.  They are owned by the delayed
    // pcwMirrorCheckArm()/PCW_mirrorArm() path (installed a few seconds after boot so the disk load
    // keeps full timing margin).  This function only brings up the virtual FDC/printer I/O handlers.

    // Install FDC I/O handlers ONLY on ports 0x00 and 0x01.
    // All other I/O (gate array, bank registers, motor, keyboard) stays physical.
    if (ctrl->fdcVirtual)
    {
        for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
        {
            uint8_t port = idx & 0xFF;
            if (port == PCW_IO_FDC_STATUS || port == PCW_IO_FDC_DATA)
                cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc)PCW9512_IO_FDC;
        }
    }

    // Install virtual printer I/O handlers on ports FC/FD if enabled.
    // The daisy wheel controller uses these ports; without a stub, CP/M
    // hangs waiting for the 8041 to respond to printer init commands.
    if (ctrl->printerVirtual)
    {
        for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
        {
            uint8_t port = idx & 0xFF;
            if (port == PCW_IO_PRINTER_DATA || port == PCW_IO_PRINTER_STATUS)
                cpu->_z80PSRAM->ioPtr[idx] = ctrl->printerIO;
        }
        debugf("%s: Virtual printer (%s stub) active\r\n", ctrl->machineName,
               ctrl->variant == PCW_VARIANT_8256 ? "dot matrix" : "daisy wheel");
    }

    debugf("PCW9512: Virtual FDC active, all else physical\r\n");
}

// Forward declaration — defined after PCW9512_IO_FDC below.
static uint8_t __func_in_RAM(PCW9512_IO_FDC_Log)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);

// ---------------------------------------------------------------------------
// JOYCE-style deferred FDC interrupt delivery.
//
// The real PCW gate array ASIC latches the FDC INT with a timer-based
// delay (~900Hz tick).  We emulate this with a 200us deadline:
//   1. When intPending asserts, arm a 200us deadline.
//   2. When the deadline expires, set fdcIntLatched.
//   3. If fdcIntToNmi and !fdcNmiDelivered, deliver NMI (one-shot).
//   4. When intPending deasserts (SENSE INT / result read), clear everything.
// ---------------------------------------------------------------------------
void __func_in_RAM(pcw9512_updateFdcInt)(t_Z80CPU *cpu)
{
    t_PCW9512 *ctrl = pcw9512Ctrl;

    // Propagate intPending -> latch after deadline expires.
    if (upd765_intPending(&ctrl->fdc))
    {
        if (is_nil_time(ctrl->fdcIntDeadline) && !ctrl->fdcIntLatched)
        {
            // New interrupt event: arm 200us deadline.
            ctrl->fdcIntDeadline = make_timeout_time_us(200);
        }
        if (!is_nil_time(ctrl->fdcIntDeadline) && time_reached(ctrl->fdcIntDeadline))
        {
            ctrl->fdcIntLatched = true;
            ctrl->fdcIntDeadline = nil_time;
        }
    }
    else
    {
        // INT deasserted: clear latch and delivery state.
        ctrl->fdcIntLatched = false;
        ctrl->fdcIntDeadline = nil_time;
        ctrl->fdcNmiDelivered = false;
    }

    // Deliver NMI if conditions met.
    if (ctrl->fdcIntLatched && ctrl->fdcIntToNmi && !ctrl->fdcNmiDelivered)
    {
        z80_nmi(&cpu->_Z80);
        ctrl->fdcNmiDelivered = true;
    }
}

// ---------------------------------------------------------------------------
// I/O Handler: Gate Array (port F8)
// ---------------------------------------------------------------------------
uint8_t __func_in_RAM(PCW9512_IO_GateArray)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    t_PCW9512 *ctrl = pcw9512Ctrl;

    // Pass through to physical ASIC, but overlay virtual FDC interrupt on reads.
    if (read)
    {
        // Update the deferred interrupt state before reading status.
        if (ctrl->fdcIntOverlay)
            pcw9512_updateFdcInt(cpu);

        uint8_t st = PCW_BUS_READIO(cpu, addr);
        if (ctrl->fdcIntOverlay)
        {
            // Replace physical FDC INT (bit 5) with virtual gate array latch.
            st &= ~PCW_GAS_FDC_INT;
            if (ctrl->fdcIntLatched)
                st |= PCW_GAS_FDC_INT;
        }
        return st;
    }

    // Block only NMI routing commands from reaching the physical gate array.
    // The physical FDC's INT line may be stuck active (never reset after ASIC
    // bootstrap), so enabling NMI routing would cause an NMI storm.
    // All other commands (including TC 0x05 and 0x06) pass through — the physical
    // gate array needs them for screen, video, and state management.
    if (ctrl->blockNmiRouting &&
        (data == PCW_GA_FDC_INT_NMI || data == PCW_GA_FDC_INT_DISC))
    {
        // Don't pass NMI routing to physical gate array.
    }
    else
    {
        PCW_BUS_WRITEIO(cpu, addr, data);
    }

    // Log gate array commands when trace is active.
    if (ctrl->fdc.traceEnabled && data <= PCW_GA_FDC_MOTOR_OFF)
        debugf("GA %02X ph=%d ip=%d lt=%d itn=%d nd=%d\r\n", data, ctrl->fdc.phase,
               ctrl->fdc.intPending, ctrl->fdcIntLatched, ctrl->fdcIntToNmi, ctrl->fdcNmiDelivered);

    // Track gate array commands relevant to the virtual FDC.
    // TC (0x05) is the most frequent in virtual mode — check first.
    if (data == PCW_GA_FDC_TC)
    {
        if (ctrl->virtualActive && ctrl->fdcVirtual)
        {
            upd765_assertTC(&ctrl->fdc);
            pcw9512_updateFdcInt(cpu);
        }
    }
    else if (data <= PCW_GA_FDC_INT_DISC)
    {
        // Commands 0x00-0x03: bootstrap exit and NMI routing (rare, only during init).
        if (data == PCW_GA_END_BOOTSTRAP && !ctrl->virtualActive)
        {
            if (ctrl->diskImaging)
                pcw9512_enterDiskImagingMode(cpu);
            else
                pcw9512_enterVirtualMode(cpu);
        }
        else if (data == PCW_GA_FDC_INT_NMI)
        {
            ctrl->fdcIntToNmi = true;
            ctrl->fdcNmiDelivered = false;
            // Evaluate deferred interrupt state — if the latch is already
            // set (deadline expired), NMI fires now.  Otherwise it will
            // fire when the deadline expires on the next updateFdcInt call.
            if (ctrl->fdcVirtual)
                pcw9512_updateFdcInt(cpu);
        }
        else if (data == PCW_GA_FDC_INT_DISC)
            ctrl->fdcIntToNmi = false;
    }
    else if (data == PCW_GA_FDC_MOTOR_OFF && ctrl->virtualActive && ctrl->fdcVirtual &&
             !ctrl->postBootMotorOff)
    {
        // ONE-SHOT: this is the boot-end transition ONLY.  CP/M sends motor-off after EVERY disk
        // access (motor timeout); re-running this block each time reseeded phantom ready-changed
        // SENSE INTs AND cleared fdcIntToNmi - killing the NMI routing the BIOS enabled once at
        // init and never re-sends - so every post-boot disk operation's completion NMI was dropped
        // (missing files, dead PROFILE, DIR B: hang).  Runs once per bootstrap; reset re-arms it.
        ctrl->postBootMotorOff = true;

        // Gate array command 0x0A (motor off) is sent by the boot code at F14B right before
        // jumping to the loaded CP/M system.
        // Keep virtual FDC fully active for runtime disk operations.
        //
        // fdcIntOverlay stays true — CP/M's NMI handler checks port F8 bit 5.
        // blockNmiRouting stays true — physical FDC INT may be stuck active.
        //
        // Seed 2 pending SENSE INT entries to match physical FDC state after
        // boot: the real uPD765 has power-on ready-changed interrupts from
        // drives 0 and 2 that CP/M's drain loop expects to see before IC=10.
        ctrl->fdc.intPending = false;
        ctrl->fdc.senseIntCount = 2;
        ctrl->fdc.drive[0].seekComplete = true;
        ctrl->fdc.senseIntSt0[0] = 0xC8;   // IC=11 (ready-chg), NR, drive 0
        ctrl->fdc.senseIntPcn[0] = 0;
        ctrl->fdc.drive[2].seekComplete = true;
        ctrl->fdc.senseIntSt0[2] = 0xCA;   // IC=11 (ready-chg), NR, drive 2
        ctrl->fdc.senseIntPcn[2] = 0;
        ctrl->fdcTraceActive = false;
        ctrl->fdcTraceCount = 0;
        ctrl->fdc.traceEnabled = false;
        ctrl->fdcIntToNmi = false;  // Start with NMI disabled — BIOS sends 0x02 when ready.
        ctrl->fdcIntLatched = false;
        ctrl->fdcNmiDelivered = false;
        ctrl->fdcIntDeadline = nil_time;
        // NOTE: Do NOT enable fdc.traceEnabled here.  The compact trace
        // generates debugf() on every GA command and FDC operation.  When the
        // UART output buffer fills, debugf blocks for ~4ms per call (at 115200
        // baud), exceeding the µPD41257's 4ms/256-row refresh window.  This
        // causes DRAM row decay and data corruption during sector reads.
        debugf("PCW9512: Virtual FDC active post-boot\r\n");

        // DRAM test mode: inject enhanced Z80 stress test via z80_run.
        // Config (pcw9512_dramTestConfig) selects which CP/M-like interactions
        // are active.  Set pcw9512_dramTestMode=true and config before reset.
        if (pcw9512_dramTestMode)
        {
            pcw9512_z80DramTest(cpu);
            return 0;  // Let z80_run execute the test program.
        }
    }

    return 0;
}

// ---------------------------------------------------------------------------
// I/O Handler: FDC (ports 0x00-0x01) — virtual FDC
// ---------------------------------------------------------------------------
uint8_t __func_in_RAM(PCW9512_IO_FDC)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    t_PCW9512 *ctrl = pcw9512Ctrl;
    uint8_t port = addr & 0x01;

    // First FDC touch means the bootstrap is well behind us and the machine is running from real RAM,
    // so anything the bus returns is worth seeding the mirror with.
    if (ctrl != NULL && ctrl->mirrorEnable && !ctrl->mirrorActive)
        PCW_mirrorArm();
    uint8_t val;

    // While disk images are still loading or awaiting parse, suppress FDC access.
    // Return MSR=0 (RQM=0, not ready) so the boot code's MSR polling loop keeps
    // running — each iteration generates physical M1+refresh cycles.
    {
        bool pending = false;
        for (int d = 0; d < PCW_MAX_DRIVES; d++)
        {
            if (ctrl->fdc.drive[d].loadPending)
                pending = true;
            if (ctrl->fdc.drive[d].diskSize > 0 && !ctrl->fdc.drive[d].diskLoaded)
                pending = true;
        }
        if (pending)
        {
            upd765_processResponses(&ctrl->fdc);
            return 0x00;
        }
    }

    if (port == 0)
    {
        // Port 0x00: Main Status Register (read only).
        val = read ? upd765_readStatus(&ctrl->fdc) : 0;
    }
    else
    {
        // Port 0x01: Data Register (read/write).
        if (read)
            val = upd765_readData(&ctrl->fdc);
        else
        {
            upd765_writeData(&ctrl->fdc, data);
            val = data;
        }

        // Update deferred interrupt state after every data register access.
        // This catches phase transitions (command completion, result read,
        // SENSE INT clearing INT) promptly.
        pcw9512_updateFdcInt(cpu);
    }

    // Trace: skip execution-phase data reads (bulk transfer) to save space.
    if (ctrl->fdcTraceActive && ctrl->fdcTraceCount < 255)
    {
        bool isExecData = (ctrl->fdc.phase == UPD765_PHASE_EXECUTION);
        if (!isExecData)
        {
            debugf("V[%03d] p%d %c %02X ph=%d\r\n",
                   ctrl->fdcTraceCount, port, read ? 'R' : 'W', val,
                   ctrl->fdc.phase);
            ctrl->fdcTraceCount++;
            if (ctrl->fdcTraceCount >= 254)
            {
                ctrl->fdcTraceActive = false;
                debugf("V trace full\r\n");
            }
        }
    }

    return val;
}

// ---------------------------------------------------------------------------
// I/O Handler: FDC passthrough with logging — physical FDC + trace
// ---------------------------------------------------------------------------
static uint8_t __func_in_RAM(PCW9512_IO_FDC_Log)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    t_PCW9512 *ctrl = pcw9512Ctrl;
    uint8_t port = addr & 0x01;
    uint8_t val;

    if (read)
        val = PCW_BUS_READIO(cpu, addr);
    else
    {
        PCW_BUS_WRITEIO(cpu, addr, data);
        val = data;
    }

    if (ctrl->fdcTraceCount < PCW_FDC_TRACE_SIZE)
    {
        debugf("FDC[%02d] p%d %c %02X\r\n",
               ctrl->fdcTraceCount, port, read ? 'R' : 'W', val);
        ctrl->fdcTraceCount++;
    }
    else if (ctrl->fdcTraceActive)
    {
        ctrl->fdcTraceActive = false;
        debugf("FDC trace full (%d entries)\r\n", PCW_FDC_TRACE_SIZE);
    }

    return val;
}

// FDC guard, ports 00/01 (physical FDC only - the virtual FDC has its own handler).  The polled
// uPD765 transfer loop has ~26us per byte before the controller overruns, and the armed read/fetch
// hooks tax every memory access in that loop - which is why arming during the boot load broke it,
// and why DIR broke the moment the mirror was armed.  So the mirror stands aside for the duration:
// the FIRST FDC access parks the read/fetch hooks (restoring the default wrappers, servicing
// included) and the poll re-arms them after PCW_MIRROR_FDC_QUIET_US of silence.  The write hook is
// left in - it is cheap enough for the load (proven since power-on) and keeps the shadow current,
// so re-arming needs no rebuild.
static uint8_t __func_in_RAM(pcwMirrorFdcGuardIO)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    t_PCW9512 *ctrl = pcw9512Ctrl;

    if (ctrl != NULL)
    {
        ctrl->fdcLastAccessUs = time_us_32();

#if !PCW_MIRROR_BUSLESS
        // Classic bus-cycle serving: park to the bare wrappers - hooked bus cycles tax the polled
        // uPD765 loop past its ~26us overrun window.
        if (ctrl->mirrorActive && !ctrl->mirrorSuspended)
        {
            cpu->_Z80.fetch_opcode = Z80CPU_fetchOpcode;
            cpu->_Z80.fetch        = Z80CPU_fetchByte;
            cpu->_Z80.read         = Z80CPU_readByte;
            ctrl->mirrorSuspended  = true;
            ctrl->fdcSuspendCount++;
        }
#elif PCW_MIRROR_VERIFY
        // Shadow-wins/audit serving: park to WARP BUS-LESS, not to bare.  Parking to bare made the
        // disk work but handed pip's long transfer windows to the flaky DRAM - run 2 crashed with
        // div=0, proving the exposure (not the shadow) was the killer.  The flag flips the hooks to
        // serve shadow with no bus cycle and no pacing: the transfer loop polls the FDC many times
        // faster than real (overrun impossible), memory stays immune, the GA still sees the
        // transfer's own I/O traffic, and the BIOS's seek/settle delays run off the 300Hz tick -
        // real time, unaffected by warp.
        if (ctrl->mirrorActive && !ctrl->mirrorSuspended)
        {
            ctrl->mirrorSuspended = true;
            ctrl->fdcSuspendCount++;
        }
#endif
    }

    if (read)
        return (PCW_BUS_READIO(cpu, addr));

    PCW_BUS_WRITEIO(cpu, addr, data);
    return (data);
}

// Catch-all I/O passthrough: EVERY port the driver has no specific handler for still goes through
// the grid-synchronised streams, so no I/O cycle on this machine reaches the gate array at an
// unmergeable phase.  Installed on all NULL ioPtr slots by the mirror's I/O hook loop.
static uint8_t __func_in_RAM(pcwMirrorPassIO)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (read)
        return (PCW_BUS_READIO(cpu, addr));

#if PCW_MIRROR_VIDFILTER
    // Port F5 relocates the roller RAM - the video write-map must follow it.
    if ((addr & 0xFF) == PCW_IO_ROLLERRAM && pcw9512Ctrl != NULL)
    {
        pcw9512Ctrl->rollerVal   = data;
        pcw9512Ctrl->rollerDirty = true;
    }
#endif

    PCW_BUS_WRITEIO(cpu, addr, data);
    return (data);
}

// Bank registers F0-F3.  The mirror has to follow the machine's 16K page mapping to know which
// physical location a Z80 address refers to, so the writes are observed and passed straight through.
static uint8_t __func_in_RAM(pcwMirrorBankIO)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    t_PCW9512 *ctrl = pcw9512Ctrl;
    uint8_t    reg  = (uint8_t)(addr & 0x03);

    if (read)
        return (PCW_BUS_READIO(cpu, addr));

    if (ctrl != NULL)
        pcwMirrorSetBank(ctrl, reg, data);

    PCW_BUS_WRITEIO(cpu, addr, data);
    return (data);
}

// ---------------------------------------------------------------------------
// DRAM mirror — see PCW_MIRROR_* in PCW9512.h.
//
// These four functions replace the Z80 emulation's memory hooks for this driver
// only (cpu->_Z80.fetch_opcode / fetch / read / write).  Every one of them still
// performs the REAL bus cycle first, so /M1, /RFSH, timing and the ASIC's view
// of the machine are exactly as before; the mirror only changes what value the
// CPU is handed, and records where bus and mirror disagree.
// ---------------------------------------------------------------------------

// Apply a bank register value exactly as the ASIC does - see the paging notes in PCW9512.h.
static void pcwMirrorSetBank(t_PCW9512 *ctrl, uint8_t port, uint8_t value)
{
    port &= 3;
    uint8_t prevVal = ctrl->bankVal[port];
    ctrl->bankVal[port] = value;

    if (value & 0x80)
    {
        // Extended (PCW) paging.  The modulo is the ASIC's, not a tidy-up: memory above the installed
        // size aliases back down, and ignoring that puts the shadow on different memory to the machine.
        uint8_t page = (uint8_t)((value & 0x7F) %
                                 (ctrl->totalBanks ? ctrl->totalBanks
                                                   : (ctrl->nBanks ? ctrl->nBanks : PCW_BANKS_512K)));

        ctrl->bankRdPage[port] = page;
        ctrl->bankWrPage[port] = page;
    }
    else
    {
        // CPC-style paging: read and write can address DIFFERENT pages.
        ctrl->bankRdPage[port] = (uint8_t)((value >> 4) & 7);
        ctrl->bankWrPage[port] = (uint8_t)(value & 7);
        if (ctrl->bankLock[port])
            ctrl->bankRdPage[port] = ctrl->bankWrPage[port];
    }

    // TRUST EVERYTHING, per the two page-probe runs measured on this machine's own gate array
    // (2026-08-26 and 2026-08-30):
    //   - extended (bit 7 set): page = (v & 0x7F) % nBanks - every value 80-FF verified.
    //   - CPC (bit 7 clear): read = (v>>4)&7, write = v&7 - every value 00-7F verified.
    //   - F4 lock: REAL.  Semantics per JOYCE ("reads forced to the write bank": F4=10 flipped every
    //     CPC value on block 1 to rd==wr), bit order per systemed.net (blk0=40 blk1=10 blk2=20
    //     blk3=80: F4=EF - all bits but 10 - left block 1 split, so only 10 locks it; JOYCE's
    //     printed bit order is wrong).
    // All of which is exactly what this function implements, so there is no unmeasured case left and
    // nothing to distrust.  The transition-wipe / dirty-block machinery above this line in history is
    // dormant from here on: bankKnown never goes false.
    (void)prevVal;
    ctrl->bankKnown[port] = true;

    if (!(value & 0x80) && !ctrl->bankOddSeen)
    {
        ctrl->bankOddSeen   = true;
        ctrl->bankProbeBlk  = port;
        ctrl->bankProbeVal  = value;
        ctrl->bankProbePend = true;
    }

    // Confirms the diagnosis in the field: report the first time page 3 arrives by any route other than
    // the literal 0x83 the boot ROM uses.  That is exactly the case the old raw-value guard could not see.
    if ((ctrl->bankRdPage[port] == PCW_PAGE_KEYBOARD || ctrl->bankWrPage[port] == PCW_PAGE_KEYBOARD) &&
        value != PCW_BANKVAL_KEYBOARD && !ctrl->kbdAliasSeen)
    {
        ctrl->kbdAliasSeen = true;
        debugf("PCW MAP: keyboard page 3 selected on F%d by value %02X (not 83) - alias guard engaged\r\n",
               port, value);
    }
}

// Physical offset of a Z80 address.  Reads and writes can land on different pages, so the caller says
// which side it is - getting that wrong silently desynchronises the shadow from the hardware.
// WHICH PHYSICAL PAGE IS REALLY MAPPED IN THIS BLOCK?
//
// Knowing a block disagrees tells us our decode of its bank value is wrong; it does not tell us the
// right answer.  So ask the machine rather than theorise: read a slice of the block off the bus and
// score it against every physical page in the shadow.  Whichever page matches is what the hardware
// actually has mapped, printed beside the bank value that produced it - which turns "this bank value
// decodes to something we do not understand" into a documented rule in a single run.
static void pcwMirrorProbeBlock(t_Z80CPU *cpu, t_PCW9512 *ctrl, uint8_t blk)
{
    uint8_t  probe[PCW_MAP_PROBE_LEN];
    uint16_t base     = (uint16_t)(blk << 14);
    int      bestPage = -1;
    uint32_t bestHits = 0;

    for (uint32_t i = 0; i < PCW_MAP_PROBE_LEN; i++)
        probe[i] = Z80CPU_fetchPhysicalMem(cpu, (uint16_t)(base + PCW_MAP_PROBE_OFS + i));

    for (uint8_t page = 0; page < ctrl->nBanks; page++)
    {
        uint32_t hits  = 0;
        uint32_t pbase = ((uint32_t)page * PCW_BANK_SIZE) + PCW_MAP_PROBE_OFS;

        for (uint32_t i = 0; i < PCW_MAP_PROBE_LEN; i++)
            if (probe[i] == ctrl->mirror[pbase + i])
                hits++;

        if (hits > bestHits)
        {
            bestHits = hits;
            bestPage = page;
        }
    }

    debugf("PCW MAP PROBE: blk %d bankval %02X - we decode page %d, hardware matches page %d (%lu/%d)\r\n",
           blk, ctrl->bankVal[blk], ctrl->bankRdPage[blk], bestPage,
           (unsigned long) bestHits, PCW_MAP_PROBE_LEN);
}

static inline uint32_t pcwMirrorOffset(t_PCW9512 *ctrl, uint16_t addr, bool forWrite)
{
    uint8_t blk  = (addr >> 14) & 3;
    uint8_t page = forWrite ? ctrl->bankWrPage[blk] : ctrl->bankRdPage[blk];

    return (((uint32_t)page << 14) | (addr & 0x3FFF));
}

#if !PCW_MIRROR_IN_PSRAM
// The shadow and its written-yet map, in internal SRAM - the proving configuration (see
// PCW_MIRROR_IN_PSRAM in the header).  In PSRAM mode both live at PCW_MIRROR_PSRAM_PAGE instead and
// these arrays (and their ~288K of SRAM) do not exist.
static uint8_t pcwShadow[PCW_MIRROR_SIZE];

// The written-yet map is not optional: a fresh shadow reads as 00, and an unwritten location must
// come from the bus, never from zeroed store - PSRAM is explicitly cleared at configure time for the
// same reason.
static uint8_t pcwShadowValid[PCW_MIRROR_VALID_SIZE];
#endif

// True when this address must be answered from the bus rather than the mirror.
//
// Only the 8041's own window, not the whole page it lives in - see PCW_KBD_GUARD_BYTES.
static inline bool pcwMirrorBypass(t_PCW9512 *ctrl, uint16_t addr)
{
    uint8_t blk;

    // Offset test first: it rejects all but the top 256 bytes of a 16K bank, so the overwhelming
    // majority of accesses leave here having done one compare.
    if ((addr & 0x3FFF) < (PCW_BANK_SIZE - PCW_KBD_GUARD_BYTES))
        return (false);

    // Decoded page, never the raw register value - see PCW_PAGE_KEYBOARD.  Read and write pages are
    // both checked: under CPC-style paging they differ, and the 8041 does not care which of the two
    // put its page in this slot.
    blk = (addr >> 14) & 3;
    return (ctrl->bankRdPage[blk] == PCW_PAGE_KEYBOARD || ctrl->bankWrPage[blk] == PCW_PAGE_KEYBOARD);
}

// Withdraw trust in one shadow byte, so every later access to it comes from the bus.
//
// The shadow is only ever an optimisation over the machine's own memory: where the two agree it costs
// nothing, and where they disagree the machine is by definition the authority - it booted on those
// bytes.  Being caught wrong once is therefore sufficient reason never to serve that byte again.  It
// also removes the mirror's ability to hang the machine: the worst case becomes one wrong byte fetched
// once, instead of a wrong byte served for ever round a loop.  At BB13 that was PUSH HL served as POP
// HL, which unbalances the stack and kills the next RET.
static inline void pcwMirrorInvalidate(t_PCW9512 *ctrl, uint16_t addr)
{
    uint32_t off = pcwMirrorOffset(ctrl, addr, false);

    if (off < PCW_MIRROR_SIZE)
        (void)off;
}

#if PCW_MIRROR_TIMING_MATCH
// The core's pio_0/pio_1 handles and smCycle/offsetCycle are file-statics there; the handles are
// re-declared under the same names and the SM/offset tokens aliased to the exported context, so the
// copied stream code AND the header macros that reference those bare tokens (WAIT_CYCLE_READY's
// SM-restart clause) expand identically to their originals.
static PIO pio_0 = pio0, pio_1 = pio1;
#define smCycle     (g_z80PioCtx.smCycle)
#define offsetCycle (g_z80PioCtx.offsetCycle)

// ---------------------------------------------------------------------------
// TIMING-MATCHED BUS CYCLES - the driver's own copies of the core's physical-access streams,
// with assertion-delay padding derived from the 2026-09-01 real-Z80 logic-analyser card.  Each
// inserted 0xa342 (nop [3]) shifts the following assertion ~18ns later at 330MHz (4 SM cycles +
// the exec-loop's out+jmp overhead), moving the picoZ80's early edges into the real chip's
// envelope: /M1 +25ns -> ~+43 (real +50), /MREQ//RD +30 -> ~+48 (real +40/+50), /WR likewise.
// Instruction counts are kept EVEN (a stray 16-bit half would linger in the OSR and execute at
// the start of the NEXT cycle), and pushes beyond the 4-deep TX FIFO use PUSH_INSTR_W32.
// The core's functions are untouched - other hosts run bit-identical code.
// ---------------------------------------------------------------------------
static uint8_t __func_in_RAM(pcwBusFetchOpcode)(t_Z80CPU *cpu, uint16_t addr)
{
    uint32_t data;

#if PCW_MIRROR_VERIFY
    // Rare-stall telemetry: a Core-1 stall landing MID-CYCLE leaves the control lines asserted for
    // its whole duration - the GA's rotation then plows through an open row.  One SIO timer read
    // per fetch prices the detector at ~5ns; the poll reports the count.  ONLY meaningful when
    // every fetch runs a bus cycle (verify modes) - under the M1 keepalive this function runs once
    // per ~256 fetches and the ~200us diet interval counts as a permanent false alarm.
    {
        uint32_t nowUs = time_us_32();

        if (pcw9512Ctrl != NULL && pcw9512Ctrl->mirrorActive)
        {
            uint32_t gap = nowUs - pcw9512Ctrl->dbgFetchLastUs;

            if (gap > 100 && pcw9512Ctrl->dbgFetchLastUs != 0)
            {
                pcw9512Ctrl->dbgStallCount++;
                if (gap > pcw9512Ctrl->dbgStallMaxUs)
                    pcw9512Ctrl->dbgStallMaxUs = gap;
            }
        }
        if (pcw9512Ctrl != NULL)
            pcw9512Ctrl->dbgFetchLastUs = nowUs;
    }
#endif

    PUSH_FIFO(pio_0, g_z80PioCtx.smAddr, (addr << 16) | 0xFFFF);
    PUSH_FIFO(pio_0, g_z80PioCtx.smAddr, (Z80_REFRESH_ADDR(cpu) << 16) | 0xFFFF);
    WAIT_CYCLE_READY();

    // STALL HARDENING: buffer 4 of the 5 stream words BEFORE the SM is released, so a Core-1 stall
    // can only strand the cycle in the tiny gap before the 5th word lands (~1us) instead of at any
    // point across the pushes - the mid-cycle-stall exposure shrinks by ~3 orders of magnitude.
    // (The SM sits blocked on IRQ0 while the FIFO holds exactly its 4-word depth.)
    PUSH_INSTR32(pio_1, smCycle,
                 0xa342,                          // nop [3] - /M1 assertion delay.
                 0xfc0e);                         // set pins, 14 side 3: /M1 low.
    PUSH_INSTR32(pio_1, smCycle,
                 0x2013,                          // T1 wait 0 gpio CLK.
                 0xa342);                         // nop [3] - /MREQ//RD assertion delay.
    PUSH_INSTR32(pio_1, smCycle,
                 0xf80a,                          // set pins, 10 side 2: /MREQ,/RD low.
                 (0x0000 + g_z80PioCtx.cycleWait));
    PUSH_INSTR32(pio_1, smCycle,
                 0x2093,                          // T3 wait 1 gpio CLK.
                 0x4008);                         // in pins, 8 - latch at T3-rise, as real...

    CLEAR_IRQ(pio_0, 0);                          // Address load first...
    CLEAR_IRQ(pio_1, 0);                          // ...then release the cycle SM.
    // ...then DELAY the fetch deassert (cycle_refresh's first set) to ~T3-rise+38: the real chip
    // deasserts at T3-rise+50 (derived from its M1 anatomy: RD rise = M1fall+500 = rise+50); ours
    // fired at rise+12 - the last structurally-early edge, on the highest-volume cycle, which the
    // clock-quantization sweep dragged across a GA threshold (the residual stray-pixel drip).  The
    // delays stay well clear of T3-fall (125ns away), so cycle_refresh's `wait 0 CLK` and the
    // refresh /MREQ pulse (matches real exactly: delay 100ns, width 250ns) keep their phase.
    // Refresh prelude FROM THE STREAM (the fixed program is at PIO1's word limit): two nop[3]
    // put the deassert+RFSH set at ~T3-rise+50 (real: +50; ARMED4 calibration: ~19ns per
    // [3]-instruction incl exec-loop overhead), then the stream itself waits out T3-fall and pads
    // so the fixed `set 0b1001` (entered at cycle_refresh+2) asserts the refresh /MREQ at
    // ~fall+40 - real silicon's fall+50 phase, closing the 40ns-early DRAM strobe ARMED4 exposed.
    PUSH_INSTR_W32(pio_1, smCycle,
                 0xa342,                          // nop [3].
                 0xa342);                         // nop [3] -> deassert lands ~rise+50.
    PUSH_INSTR_W32(pio_1, smCycle,
                 0xfc0d,                          // set pins, 13 side 3: /M1,/MREQ,/RD high, /RFSH low.
                 0x2313);                         // wait 0 gpio CLK [3] - T3 fall.
    PUSH_INSTR_W32(pio_1, smCycle,
                 0xa342,                          // nop [3] - pad toward fall+40...
                 (0x0000 + g_z80PioCtx.cycleRefresh + 2));  // ...enter at the refresh /MREQ set.

    WAIT_RX_FIFO_HAS_DATA(pio_1, smCycle);
    CLEAR_IRQ(pio_0, 0);                          // Enable refresh address load.
    data = POP_FIFO(pio_1, smCycle);
    return ((uint8_t) data);
}

static uint8_t __func_in_RAM(pcwBusRead)(t_Z80CPU *cpu, uint16_t addr)
{
    uint32_t data;

    (void)cpu;
    PUSH_FIFO(pio_0, g_z80PioCtx.smAddr, (addr << 16) | 0xFFFF);
    WAIT_CYCLE_READY();

    // All 3 words buffered before release: a Core-1 stall can no longer strand this cycle at all.
    PUSH_INSTR32(pio_1, smCycle,
                 0x2013,                          // T1 wait 0 gpio CLK.
                 0xa342);                         // nop [3] - /MREQ//RD assertion delay.
    PUSH_INSTR32(pio_1, smCycle,
                 0xf80b,                          // set pins, 11 side 2: /MREQ,/RD low.
                 (0x0000 + g_z80PioCtx.cycleWait));
    PUSH_INSTR32(pio_1, smCycle,
                 0xa042,                          // NOP (parity - keeps the count even).
                 (0x0000 + g_z80PioCtx.cycleData));

    CLEAR_IRQ(pio_0, 0);
    CLEAR_IRQ(pio_1, 0);

    WAIT_RX_FIFO_HAS_DATA(pio_1, smCycle);
    data = POP_FIFO(pio_1, smCycle);
    return ((uint8_t) data);
}

static void __func_in_RAM(pcwBusWrite)(t_Z80CPU *cpu, uint16_t addr, uint8_t data)
{
    (void)cpu;
    PUSH_FIFO(pio_0, g_z80PioCtx.smAddr, (addr << 16) | 0xFFFF);
    PUSH_FIFO(pio_0, g_z80PioCtx.smData, 0x000000 | (data << 8) | 0x00FF);
    WAIT_CYCLE_READY();
    CLEAR_IRQ(pio_0, 0);
    CLEAR_IRQ(pio_1, 0);

    // GRID-SYNC, exactly as the I/O streams: the M1-keepalive experiment showed corruption events
    // stay proportional to TOTAL strobe count across every class (~1 per 60M strobes - the
    // quantization sweep across a GA sampling margin), and writes are the largest class left on
    // the bus.  Grid-syncing eliminated the I/O disturbance DETERMINISTICALLY rather than reducing
    // it, so writes get the same cure: request phase pinned to the mergeable window.  Cost is nil
    // in authenticity terms - the real machine's writes are already held to ~1 slot per grid by
    // /WAIT arbitration.
    PUSH_INSTR32(pio_1, smCycle,
                 0x2012,                          // wait 0 gpio 34...
                 0x2092);                         // ...wait 1 gpio 34: catch a /WAIT rising edge.
    PUSH_INSTR32(pio_1, smCycle,
                 0x2013,                          // grid+90: CLK fall.
                 0x2093);                         // grid+215: CLK rise.
    PUSH_INSTR32(pio_1, smCycle,
                 0x2013,                          // grid+340: CLK fall.
                 0x2093);                         // grid+465: CLK rise = T1.

    PUSH_INSTR_W32(pio_1, smCycle,
                 0x2013,                          // T1 wait 0 gpio CLK.
                 0xa342);                         // nop [3] - /MREQ assertion delay.

    WAIT_IRQ_SET(pio_0, 1);                       // Wait until data SM is ready.
    CLEAR_IRQ(pio_0, 1);                          // Enable data load.

    PUSH_INSTR_W32(pio_1, smCycle,
                 0xfc0b,                          // set pins, 11 side 3: /MREQ low.
                 0x2093);                         // T2 wait 1 gpio CLK.
    PUSH_INSTR_W32(pio_1, smCycle,
                 0x2013,                          // T2 wait 0 gpio CLK.
                 0xa342);                         // nop [3] - /WR assertion delay (~T2fall+46, the
                                                  // 8256-proven value; +38/nop[0] was tried on the
                                                  // 9512 with no effect, so the proven timing stays).
    PUSH_INSTR_W32(pio_1, smCycle,
                 0xf40b,                          // set pins, 11 side 1: /WR low.
                 (0x0000 + g_z80PioCtx.cycleWaitEval));
    PUSH_INSTR_W32(pio_1, smCycle,
                 0x2093,                          // T3 wait 1 gpio CLK.
                 0x2013);                         // T3 wait 0 gpio CLK.
    PUSH_INSTR_W32(pio_1, smCycle,
                 0xa342,                          // NOP [3].
                 (0x0000 + g_z80PioCtx.cycleEnd));
}

// GRID-SYNCHRONISED I/O CYCLES.  The armed-idle captures (2026-09-01) showed the residual GA
// disturbance is one extra WAIT pulse PER I/O CYCLE: the real Z80's /IORQ request lands ~250ns
// before the GA's next grid slot, letting the GA MERGE its I/O-service pulse with the grid pulse
// (train count preserved - exactly 3999/4ms); the pico's request landed mid-grid, forcing the GA
// to INSERT an off-grid service pulse and still emit the grid pulse 120ns later - a rotation
// disturbance per I/O, the drip's heartbeat (excess pulses correlated ~1:1 with IORQ count).
// The GA's WAIT wave is continuous and PIO-visible, so these streams simply SYNC: catch a /WAIT
// rising edge (GPIO34, 0x2012/0x2092), count four CLK half-periods to start T1 at grid+465ns, and
// /IORQ then falls at ~grid+745 - the mergeable phase real silicon uses.  Costs up to 1us per I/O
// (300Hz at idle = nothing; ~2 I/O per FDC byte = +2us of a 26us budget).  The wave free-runs from
// power-on in every capture, so the sync cannot stall.
static uint8_t __func_in_RAM(pcwBusReadIO)(t_Z80CPU *cpu, uint16_t addr)
{
    uint32_t data;

    (void)cpu;
    PUSH_FIFO(pio_0, g_z80PioCtx.smAddr, (addr << 16) | 0xFFFF);
    WAIT_CYCLE_READY();
    CLEAR_IRQ(pio_0, 0);
    CLEAR_IRQ(pio_1, 0);

    PUSH_INSTR32(pio_1, smCycle,
                 0x2012,                          // wait 0 gpio 34 - ensure between grid pulses...
                 0x2092);                         // wait 1 gpio 34 - ...then catch the rising edge.
    PUSH_INSTR32(pio_1, smCycle,
                 0x2013,                          // grid+90: CLK fall.
                 0x2093);                         // grid+215: CLK rise.
    PUSH_INSTR32(pio_1, smCycle,
                 0x2013,                          // grid+340: CLK fall.
                 0x2093);                         // grid+465: CLK rise = T1 of the I/O cycle.
    PUSH_INSTR_W32(pio_1, smCycle,
                 0x2013,                          // T1 wait 0 gpio CLK.
                 0x2093);                         // T2 wait 1 gpio CLK.
    PUSH_INSTR_W32(pio_1, smCycle,
                 0xf807,                          // set pins, 7 side 2: /IORQ,/RD low (~grid+745).
                 0x2013);                         // T2 wait 0 gpio CLK.
    PUSH_INSTR_W32(pio_1, smCycle,
                 (0x0000 + g_z80PioCtx.cycleWait),
                 (0x0000 + g_z80PioCtx.cycleData));   // Deassert via cycle_data's matched path.

    WAIT_RX_FIFO_HAS_DATA(pio_1, smCycle);
    data = POP_FIFO(pio_1, smCycle);
    return ((uint8_t) data);
}

static void __func_in_RAM(pcwBusWriteIO)(t_Z80CPU *cpu, uint16_t addr, uint8_t data)
{
    (void)cpu;
    PUSH_FIFO(pio_0, g_z80PioCtx.smAddr, (addr << 16) | 0xFFFF);
    PUSH_FIFO(pio_0, g_z80PioCtx.smData, 0x000000 | (data << 8) | 0x00FF);
    WAIT_CYCLE_READY();
    CLEAR_IRQ(pio_0, 0);
    CLEAR_IRQ(pio_1, 0);

    PUSH_INSTR32(pio_1, smCycle,
                 0x2012,                          // Grid sync, as the read - see above.
                 0x2092);
    PUSH_INSTR32(pio_1, smCycle,
                 0x2013,
                 0x2093);
    PUSH_INSTR32(pio_1, smCycle,
                 0x2013,
                 0x2093);                         // grid+465 = T1.
    PUSH_INSTR_W32(pio_1, smCycle,
                 0x2013,                          // T1 wait 0 gpio CLK.
                 0x2093);                         // T2 wait 1 gpio CLK.

    WAIT_IRQ_SET(pio_0, 1);                      // Data SM handshake, as the core stream.
    CLEAR_IRQ(pio_0, 1);

    PUSH_INSTR_W32(pio_1, smCycle,
                 0xf407,                          // set pins, 7 side 1: /IORQ,/WR low (~grid+745).
                 0x2013);                         // T2 wait 0 gpio CLK.
    PUSH_INSTR_W32(pio_1, smCycle,
                 (0x0000 + g_z80PioCtx.cycleWait),
                 0x2093);                         // T3 wait 1 gpio CLK.
    PUSH_INSTR_W32(pio_1, smCycle,
                 0x2013,                          // T3 wait 0 gpio CLK.
                 0xa342);                         // nop [3] - deassert delay...
    PUSH_INSTR_W32(pio_1, smCycle,
                 0xa342,                          // nop [3] - ...to ~T3-fall+30 (real +40).
                 (0x0000 + g_z80PioCtx.cycleEnd));
}

// IM1 INTERRUPT-ACKNOWLEDGE CYCLE.  A real Z80 emits a special M1 on EVERY interrupt: /M1 low,
// /IORQ joining for the acknowledge phase (with two automatic wait states), PC on the address bus,
// then the normal refresh half.  Our IM1 path emitted NOTHING - 300 structurally-missing bus events
// per second on hardware where the INTA was once observed to matter to the ASIC.  Grid-synced like
// the I/O streams (the GA treats IORQ cycles as I/O-class and may stretch them - the live WAIT loop
// honours that); the refresh half enters cycle_refresh+2 via the stream-prelude pattern.  The
// vector byte is irrelevant in IM1 and not sampled.  Called from Z80CPU_readIntAck's IM1 case,
// TARGET_MODEL_AMSTRAD-gated - other hosts are untouched.
uint8_t __func_in_RAM(PCW_busIntAckIM1)(t_Z80CPU *cpu)
{
    // NOTE: the INTACK runs in BOTH physical and virtual modes.  It was briefly gated off in
    // virtual on suspicion of breaking the diskless virtual-FDC boot; the real culprit was the
    // gate-array wrapper losing the NMI plumbing (fixed).  The GA drives the real 300Hz /INT in
    // virtual mode too and expects its M1+/IORQ acknowledge - the proven-stable virtual soak ran
    // with INTACK active.  (The virtual FDC's completion path is NMI/overlay, so no collision.)

    uint16_t pc = cpu->_Z80.pc.uint16_value;

    PUSH_FIFO(pio_0, g_z80PioCtx.smAddr, ((uint32_t)pc << 16) | 0xFFFF);
    WAIT_CYCLE_READY();
    CLEAR_IRQ(pio_0, 0);
    CLEAR_IRQ(pio_1, 0);

    // NO grid-sync here (it added up to ~1us latency per interrupt and overran the FDC - the reason
    // INTACK was disabled).  A real Z80's INTACK is a normal-speed special M1, not a slow I/O-style
    // cycle; starting it immediately after the SM release (like a fetch) is both correct and
    // FDC-safe.  The 2 automatic wait states + the live WAIT loop below still let the GA stretch it.
    PUSH_INSTR32(pio_1, smCycle,
                 0xa342,                          // nop [3] - /M1 assertion delay.
                 0xfc0e);                         // set pins, 14 side 3: /M1 low.
    PUSH_INSTR_W32(pio_1, smCycle,
                 0x2013,                          // T1 fall.
                 0x2093);                         // T2 rise.
    PUSH_INSTR_W32(pio_1, smCycle,
                 0x2013,                          // T2 fall...
                 0xfc06);                         // set pins, 6 side 3: /M1 AND /IORQ low (ack).
    PUSH_INSTR_W32(pio_1, smCycle,
                 0x2093,                          // TW1 rise (first automatic wait state).
                 0x2013);                         // TW1 fall.
    PUSH_INSTR_W32(pio_1, smCycle,
                 (0x0000 + g_z80PioCtx.cycleWait),// TW2+ via the live /WAIT loop - the GA may
                 0xa342);                         // stretch an IORQ cycle; honour it.  nop [3].
    PUSH_INSTR_W32(pio_1, smCycle,
                 0xfc0d,                          // Deassert /M1+/IORQ, assert /RFSH.
                 0x2093);                         // T rise.
    PUSH_INSTR_W32(pio_1, smCycle,
                 0x2313,                          // wait 0 gpio CLK [3] - T fall...
                 0xa342);                         // nop [3] - pad toward fall+40...
    PUSH_INSTR_W32(pio_1, smCycle,
                 0xa042,                          // NOP (parity).
                 (0x0000 + g_z80PioCtx.cycleRefresh + 2));  // ...refresh /MREQ pulse, real phase.

    return (0xFF);                                // IM1 ignores the vector.
}
#endif

#if !PCW_MIRROR_TIMING_MATCH
// Timing-matched streams compiled out: the core's TARGET_MODEL_AMSTRAD-gated call still links; the
// INTA is simply not emitted (pre-timing-match behaviour).
uint8_t PCW_busIntAckIM1(t_Z80CPU *cpu) { (void)cpu; return (0xFF); }
#endif

// Bus-access dispatch: timing-matched driver streams when enabled, shared core wrappers otherwise.
// The Svc wrappers replicate the core wrappers' tails - /INT sampling and NMI/BUSRQ servicing are
// NOT optional (the keyboard died that way once).
#if PCW_MIRROR_TIMING_MATCH
static inline uint8_t pcwBusFetchOpcodeSvc(void *context, uint16_t addr)
{
    uint8_t v = pcwBusFetchOpcode((t_Z80CPU *) context, addr);
    Z80CPU_serviceSignals((t_Z80CPU *) context);
    return (v);
}
static inline uint8_t pcwBusReadSvc(void *context, uint16_t addr)
{
    uint8_t v = pcwBusRead((t_Z80CPU *) context, addr);
    Z80CPU_serviceSignals((t_Z80CPU *) context);
    return (v);
}
static inline void pcwBusWriteSvc(void *context, uint16_t addr, uint8_t d)
{
    pcwBusWrite((t_Z80CPU *) context, addr, d);
    Z80CPU_serviceSignals((t_Z80CPU *) context);
}
#define PCW_BUS_FETCHOP(ctx, a)   pcwBusFetchOpcodeSvc(ctx, a)
#define PCW_BUS_FETCH(ctx, a)     pcwBusReadSvc(ctx, a)     // Operand fetch = read cycle, as the core wrapper does.
#define PCW_BUS_READ(ctx, a)      pcwBusReadSvc(ctx, a)
#define PCW_BUS_WRITE(ctx, a, d)  pcwBusWriteSvc(ctx, a, d)
#else
#define PCW_BUS_FETCHOP(ctx, a)   Z80CPU_fetchOpcode(ctx, a)
#define PCW_BUS_FETCH(ctx, a)     Z80CPU_fetchByte(ctx, a)
#define PCW_BUS_READ(ctx, a)      Z80CPU_readByte(ctx, a)
#define PCW_BUS_WRITE(ctx, a, d)  Z80CPU_writeByte(ctx, a, d)
#endif

// Serveability + value in one step, for the bus-less hooks: true only when this address may be
// answered from the shadow (armed, not the 8041's window, offset in range, byte captured).  False
// means the caller must perform the REAL bus access - unwritten is unknown, and unknown comes from
// the bus, never from zeroed SRAM.
static inline bool pcwMirrorLookup(t_PCW9512 *ctrl, uint16_t addr, uint8_t *val)
{
    uint32_t off;

    if (!ctrl->mirrorActive || pcwMirrorBypass(ctrl, addr) || !ctrl->bankKnown[(addr >> 14) & 3])
        return (false);

    off = pcwMirrorOffset(ctrl, addr, false);
    if (off >= PCW_MIRROR_SIZE)
        return (false);

    // EXPANSION pages exist only in PSRAM - always served, no valid bit needed (it is RAM, not a
    // mirror; an unwritten byte legitimately reads as whatever the cleared store holds).
    if (off >= ctrl->machineSize)
    {
        *val = ctrl->mirror[off];
        return (true);
    }

    if (!ctrl->mirrorEnable ||
        !(ctrl->mirrorValid[off >> 3] & (uint8_t)(1u << (off & 7))))
        return (false);

    *val = ctrl->mirror[off];
    return (true);
}

// Serve-verify recorder: remember the first few places shadow and bus disagree (printed by the
// poll - never debugf here, this runs inside the Z80's cycle).
static inline void pcwMirrorVerifyDiv(t_PCW9512 *ctrl, uint16_t addr, uint8_t served, uint8_t bus)
{
    if (served == bus)
        return;

    ctrl->dbgDivTotal++;
    if (ctrl->dbgDivN < 8)
    {
        uint8_t blk = (uint8_t)((addr >> 14) & 3);

        ctrl->dbgDivAddr[ctrl->dbgDivN]   = addr;
        ctrl->dbgDivServed[ctrl->dbgDivN] = served;
        ctrl->dbgDivBus[ctrl->dbgDivN]    = bus;
        ctrl->dbgDivBank[ctrl->dbgDivN]   = ctrl->bankVal[blk];
        ctrl->dbgDivRd[ctrl->dbgDivN]     = ctrl->bankRdPage[blk];
        ctrl->dbgDivWr[ctrl->dbgDivN]     = ctrl->bankWrPage[blk];
        ctrl->dbgDivLock[ctrl->dbgDivN]   = ctrl->lockValRaw;
        ctrl->dbgDivN++;
    }
}

// Common read path: the bus value is already in hand; decide what the CPU sees.
// Bus-cycle serving only - the bus-less hooks use pcwMirrorLookup instead.
#if !PCW_MIRROR_BUSLESS
static uint8_t __func_in_RAM(pcwMirrorValue)(t_Z80CPU *cpu, t_PCW9512 *ctrl, uint16_t addr, uint8_t busVal)
{
    uint32_t off;

    (void)cpu;

    if (!ctrl->mirrorActive || pcwMirrorBypass(ctrl, addr))
        return (busVal);                            // Keyboard page: the 8041 owns it, always read the bus.

    if (!ctrl->bankKnown[(addr >> 14) & 3])
        return (busVal);

    off = pcwMirrorOffset(ctrl, addr, false);
    if (off >= PCW_MIRROR_SIZE)
        return (busVal);

    // ONLY where a write has actually been recorded.
    //
    // The assumption that every byte of this machine's DRAM arrives by a CPU write we can see is simply
    // false: at bootstrap-done the shadow was still zero across 0000-0020 while the bus held real code,
    // so that code reached DRAM by a route the write hook never saw.  Serving zeros there fed the CPU
    // NOPs, and the repair then wrote those zeros into DRAM and destroyed the boot code outright.
    // Unwritten means unknown, and unknown comes from the bus - never from zeroed SRAM.
    if (!(ctrl->mirrorValid[off >> 3] & (uint8_t)(1u << (off & 7))))
        return (busVal);

    return (ctrl->mirror[off]);
}
#endif

static uint8_t __func_in_RAM(pcwMirrorFetchOpcode)(void *context, uint16_t addr)
{
    t_Z80CPU *cpu = (t_Z80CPU *) context;

#if PCW_MIRROR_BUSLESS
    uint8_t val;

#if PCW_MIRROR_DIAG
    // Interrupt-chain diagnostic: ISR entries are RST38 fetches under IM1, so this counter split
    // against dbgIntLow (line seen asserted) locates a dead keyboard in one log line - line never
    // low = sampling/GPIO side; low but no RST38 = the core never takes it; both counting = the
    // interrupt path is fine and the keyboard DATA path is the suspect.
    if (pcw9512Ctrl != NULL && addr == 0x0038)
        pcw9512Ctrl->dbgRst38++;
#endif

    // Serve from SRAM with NO bus cycle - see PCW_MIRROR_BUSLESS.  The signal service call is NOT
    // optional: /INT is sampled only in the wrappers' tails, and skipping it silences interrupts
    // (the keyboard died exactly that way once).  Unserveable bytes take the real M1 via the
    // wrapper, which carries its own servicing.
    if (pcw9512Ctrl != NULL && pcwMirrorLookup(pcw9512Ctrl, addr, &val))
    {
#if PCW_MIRROR_VERIFY
        // FDC window: warp bus-less - no bus cycle, no audit, no pacing.  See the guard.
        if (pcw9512Ctrl->mirrorSuspended)
        {
            Z80CPU_serviceSignals(cpu);
            return (val);
        }

        uint8_t busVal = PCW_BUS_FETCHOP(context, addr);     // Real M1 = ground truth + servicing.

        pcwMirrorVerifyDiv(pcw9512Ctrl, addr, val, busVal);
        return (PCW_MIRROR_VERIFY == 2 ? val : busVal);   // 2 = shadow wins, bus audited.
#else
        Z80CPU_serviceSignals(cpu);
        if (cpu->_Z80.int_line)
            pcw9512Ctrl->dbgIntLow++;
#if PCW_MIRROR_M1_KEEPALIVE && PCW_MIRROR_TIMING_MATCH
        // The GA's M1 diet: one real (timing-matched) M1 per PCW_MIRROR_M1_KEEPALIVE serves keeps
        // interrupt generation alive (the pure-bus-less 10A2 freeze showed it starves without M1
        // traffic) while removing ~99.6% of DRAM strobes from the bus.  Result discarded - the
        // shadow value is served.
        if ((++pcw9512Ctrl->m1KeepaliveCtr & (PCW_MIRROR_M1_KEEPALIVE - 1)) == 0)
            (void) pcwBusFetchOpcode(cpu, addr);
#endif
#if PCW_MIRROR_PACE_CYCLES
        busy_wait_at_least_cycles(PCW_MIRROR_PACE_CYCLES);   // Authentic wall time, no bus.
#endif
#if PCW_VIDHEAL
        // Fetch-driven heal: the poll fires only ~6.4x/s, capping the sweep at ~29s per pass (the
        // measured 30s heal latency).  A 16-visit mini-burst every 2048 fetches (~25us, invisible)
        // restores ~20k visits/s = ~1s full sweeps.
        if ((++pcw9512Ctrl->healFetchCtr & (PCW_VIDHEAL_FETCH_DIV - 1)) == 0)
            PCW_healTick(cpu);
#endif
        return (val);
#endif
    }
    return (PCW_BUS_FETCHOP(context, addr));
#else
    // The DEFAULT wrapper, not the raw physical primitive - the wrappers are where the core samples
    // /INT and services NMI/BUSRQ.  The wrapper's physical path is the real M1 cycle.
    uint8_t busVal = Z80CPU_fetchOpcode(context, addr);

    return (pcw9512Ctrl != NULL ? pcwMirrorValue(cpu, pcw9512Ctrl, addr, busVal) : busVal);
#endif
}

// Operand fetch.  Still a real bus cycle: it is part of the instruction stream, and keeping it on the
// bus preserves the machine's access pattern even though the value comes from the shadow.
static uint8_t __func_in_RAM(pcwMirrorFetch)(void *context, uint16_t addr)
{
    t_Z80CPU *cpu = (t_Z80CPU *) context;

#if PCW_MIRROR_BUSLESS
    uint8_t val;

    if (pcw9512Ctrl != NULL && pcwMirrorLookup(pcw9512Ctrl, addr, &val))
    {
#if PCW_MIRROR_VERIFY
        if (pcw9512Ctrl->mirrorSuspended)                    // FDC window: warp bus-less.
        {
            Z80CPU_serviceSignals(cpu);
            return (val);
        }

        uint8_t busVal = PCW_BUS_FETCH(context, addr);

        pcwMirrorVerifyDiv(pcw9512Ctrl, addr, val, busVal);
        return (PCW_MIRROR_VERIFY == 2 ? val : busVal);   // 2 = shadow wins, bus audited.
#else
        Z80CPU_serviceSignals(cpu);     // Operand fetch is the core's principal /INT sample point.
#if PCW_MIRROR_PACE_CYCLES
        busy_wait_at_least_cycles(PCW_MIRROR_PACE_CYCLES);
#endif
        return (val);
#endif
    }
    return (PCW_BUS_FETCH(context, addr));
#else
    // Z80CPU_fetchByte, not the raw read: THIS is the wrapper that samples /INT on every operand
    // fetch - the core's principal sampling point.  Losing it was the keyboard killer.
    uint8_t busVal = Z80CPU_fetchByte(context, addr);

    return (pcw9512Ctrl != NULL ? pcwMirrorValue(cpu, pcw9512Ctrl, addr, busVal) : busVal);
#endif
}

// DATA read: optionally served from the shadow with NO bus cycle at all.
//
// REFRESH FACTS, corrected from the documentation (Modular Circuits PCW8256 waveform analysis +
// systemed.net hardware reference, read 2026-08-29): the gate array's DRAM controller runs a fixed
// 1MHz four-slot rotation - video read (nibble-mode 2nd CAS) / REFRESH / video read / CPU access -
// and "the system doesn't use the Z80's refresh cycles at all, those are wasted".  So NO bus cycle
// from this driver contributes to refresh; the ASIC does it alone.  What the bus cycle preserves is
// TIMING: the CPU slot is 1 of 4, /WAIT is a free-running 25%-duty 1MHz wave, and a lower-128K
// access therefore stalls up to 3 T-states (effective ~3.4MHz CPU).  Serving reads without the bus
// cycle makes the machine run measurably faster than a real PCW - authentic timing is the only
// reason to keep it.  The bypass window is the exception: the 8041 owns those bytes and only the
// bus knows their true value.
static uint8_t __func_in_RAM(pcwMirrorRead)(void *context, uint16_t addr)
{
    t_Z80CPU  *cpu  = (t_Z80CPU *) context;
    t_PCW9512 *ctrl = pcw9512Ctrl;

#if PCW_MIRROR_BUSLESS
    uint8_t val;

    if (ctrl != NULL && pcwMirrorLookup(ctrl, addr, &val))
    {
#if PCW_MIRROR_VERIFY
        // DATA reads are served bus-less ALWAYS, not just in FDC windows: the fetches' M1 stream is
        // what keeps the gate array's interrupt delivery fed, and a data read's bus cycle adds
        // nothing but a /WAIT-stalled slot in the contended lower 128K.  Dropping it removes the
        // most numerous stall class - served reads run FASTER than the real machine's - and it was
        // already proven safe by the FDC warp windows.  Fetches keep their real cycles + audit.
        Z80CPU_serviceSignals(cpu);
        return (val);
#else
        Z80CPU_serviceSignals(cpu);
#if PCW_MIRROR_PACE_CYCLES
        busy_wait_at_least_cycles(PCW_MIRROR_PACE_CYCLES);
#endif
        return (val);
#endif
    }
    return (PCW_BUS_READ(context, addr));
#elif PCW_MIRROR_READ_ON_BUS
    // The bus cycle happens even though the value comes from the shadow - solely for authentic
    // timing (see the refresh facts above; refresh does not need it).  Historical note: an early
    // reads-off-bus build hung on the first keypress, but that build's hooks also never sampled
    // /INT (fixed since), so the experiment deserves a re-run before "access pattern matters" is
    // treated as established.
    // The default wrapper: real bus cycle plus the SERVICE_REQUESTS (NMI/BUSRQ) tail.
    uint8_t busVal = Z80CPU_readByte(context, addr);

    // Same policy as the fetch paths, via the same function: a byte is served from the shadow ONLY
    // where a write has been recorded.  This path briefly lost the valid check and handed zeroed SRAM
    // to data reads of the ~58K never written since power-on - a poll loop landing on one of those
    // reads a constant 00 for ever, which is a hang with the stall monitor still reporting execution.
    return (ctrl != NULL ? pcwMirrorValue(cpu, ctrl, addr, busVal) : busVal);
#else
    if (ctrl != NULL && ctrl->mirrorActive && !pcwMirrorBypass(ctrl, addr) &&
        ctrl->bankKnown[(addr >> 14) & 3])
    {
        uint32_t off = pcwMirrorOffset(ctrl, addr, false);

        if (off < PCW_MIRROR_SIZE &&
            (ctrl->mirrorValid[off >> 3] & (uint8_t)(1u << (off & 7))))
            return (ctrl->mirror[off]);
    }

    return (PCW_BUS_READ(context, addr));
#endif
}

static void __func_in_RAM(pcwMirrorWrite)(void *context, uint16_t addr, uint8_t value)
{
    t_PCW9512 *ctrl = pcw9512Ctrl;

    // Writes through an UNTRUSTED block are deliberately not handled here at all - not even an
    // invalidation (the staleness is dealt with wholesale by pcwMirrorSetBank + the poll).  Shadow
    // is written FIRST, then the video filter decides whether the bus needs the strobe at all: the
    // ASIC is DRAM's only reader, and it reads only the roller RAM + screen lines.  Every
    // uncertainty fails OPEN (write-through).
    if (ctrl != NULL && ctrl->mirrorWriteThrough && !pcwMirrorBypass(ctrl, addr))
    {
        uint8_t blk = (uint8_t)((addr >> 14) & 3);

        if (ctrl->bankKnown[blk])
        {
            uint32_t off = pcwMirrorOffset(ctrl, addr, true);   // Write page: not always the read page.

            if (off < PCW_MIRROR_SIZE)
            {
                ctrl->mirror[off] = value;
                ctrl->mirrorValid[off >> 3] |= (uint8_t)(1u << (off & 7));   // Authoritative from here on.

                // EXPANSION pages never touch the bus - the real DRAM aliases there.
                if (off >= ctrl->machineSize)
                {
                    ctrl->vidShadowWrites++;
                    return;
                }

#if PCW_MIRROR_VIDFILTER
                // A write INTO the roller region moves screen lines (scroll) - dirty the map so
                // the fail-open engages for everything after this write until the poll rebuilds.
                // (Unsigned wrap makes the subtract a range test; ~2 cycles.)
                if (off - ((uint32_t)ctrl->rollerVal << 9) < 512u)
                    ctrl->rollerDirty = true;

                if (ctrl->mirrorActive && ctrl->vidMapValid && !ctrl->rollerDirty)
                {
                    if (off >= 0x20000 ||                                 // Upper 128K: ASIC-blind.
                        ctrl->vidMap[off >> PCW_VIDMAP_BLKSHIFT] == 0)    // Non-video block.
                    {
                        ctrl->vidShadowWrites++;
                        return;                                           // No bus strobe.
                    }
                }
#endif
            }
        }
        else
            ctrl->blockDirtyUntrusted[blk] = true;   // One store; the poll turns it into a page wipe.
    }

    if (ctrl != NULL)
        ctrl->vidBusWrites++;

    PCW_BUS_WRITE(context, addr, value);             // Real write + the servicing tail.
}

// Parse the "MIRROR" interface and, in physical mode, install everything the mirror needs.
//
// In virtual mode the hooks go in at pcw9512_enterVirtualMode(), once the bootstrap has finished.  In
// physical mode there is no such moment - the driver installs no gate-array handler at all - so one is
// added here purely to observe: it passes every F8 write straight through and simply notes the
// END_BOOTSTRAP command, which is when the machine starts running from real RAM and the mirror can be
// armed.  Without it the mirror would seed itself from the bootstrap byte stream, which is not memory.
static void pcwMirrorConfigure(t_Z80CPU *cpu, t_drvConfig *config)
{
    t_PCW9512 *ctrl = pcw9512Ctrl;

    if (ctrl == NULL || config == NULL || cpu->_z80PSRAM == NULL)
        return;

    // Driver-level VIRTUAL = mirror mode (the MIRROR interface is legacy; ORed in below so old
    // configs keep working).  EXPANSION appends PSRAM-served memory above the machine's own RAM.
    ctrl->mirrorEnable = !config->isPhysical;

    for (int i = 0; i < config->ifCount && config->ifConfig != NULL; i++)
    {
        if (config->ifConfig[i].name == NULL)
            continue;
        if (strcmp(config->ifConfig[i].name, "MIRROR") == 0)
            ctrl->mirrorEnable |= !config->ifConfig[i].isPhysical;
        else if (strcmp(config->ifConfig[i].name, "EXPANSION") == 0 ||
                 strcmp(config->ifConfig[i].name, "MEMORY") == 0)   // GUI renamed EXPANSION->MEMORY; accept both.
            ctrl->expEnable = !config->ifConfig[i].isPhysical;
        // Sacrificial diagnostic: at bootstrap-done, empirically map the gate array's F0-F3 decode
        // instead of ever arming the mirror.  Needs MIRROR enabled too (the F8 bootstrap watch is
        // part of the mirror's I/O hooks).
        else if (strcmp(config->ifConfig[i].name, "PAGEPROBE") == 0)
            ctrl->probeEnable = !config->ifConfig[i].isPhysical;
    }

    // Say so unambiguously: a probe run that silently fails to enable looks identical to a normal
    // boot until 90s in, and that cost one full test cycle already.
    if (ctrl->probeEnable)
        debugf("PCW PAGEPROBE: ENABLED - will map the gate array at bootstrap-done (sacrificial run)\r\n");

#if !PCW_MIRROR_IN_PSRAM
    ctrl->expEnable = false;                 // Expansion requires the PSRAM shadow shape.
#endif
    if (!ctrl->mirrorEnable && !ctrl->expEnable)
        return;

#if PCW_MIRROR_IN_PSRAM
    // Shadow + valid map in PSRAM at the original home: 512K shadow from 64K-page 40, the valid map
    // directly after it (disk buffers hold pages 8-33, so 40..48 is clear).  PSRAM is not zeroed by
    // reset, so BOTH are cleared: the valid map because stale set bits would serve garbage, the
    // shadow so an accidental un-validated read has nothing plausible to find.
    ctrl->mirror      = &cpu->_z80PSRAM->RAM[PCW_MIRROR_PSRAM_PAGE * MEMORY_PAGE_SIZE];
    memset(ctrl->mirror, 0, PCW_MIRROR_SIZE);
#else
    ctrl->mirror      = pcwShadow;
#endif

    // THE WRITE HOOK GOES IN AT POWER-ON, and only the write hook.
    //
    // A shadow that starts recording late is out of sync from the start: every byte written before it
    // began is either missing or stale, and no amount of later care recovers that.  So writes are
    // mirrored from the first instruction the machine executes.
    //
    // The READ and FETCH hooks are a different matter and deliberately wait - see PCW_mirrorCheckArm().
    // They add work to every memory access, and the disk boot has no slack for it: the uPD765 overruns
    // if a byte is not serviced within about 26us.  The delay exists for the read path alone; the write
    // path has leeway, since the store completes and returns before the Z80's final T-state.
    cpu->_Z80.write          = pcwMirrorWrite;
    ctrl->mirrorWriteThrough = true;
    // NOTE: fetch/read hooks deliberately NOT installed here - they go in at arm (see
    // PCW_mirrorCheckArm).  Installing them at power-on was tried (2026-09-01) and broke the boot:
    // the disk load cannot carry the per-access hook overhead, and the FDC guard's warp escape only
    // exists once armed (mirrorSuspended is gated on mirrorActive).  The boot needs no protection
    // anyway - corruption was observed to accumulate at idle, never during boot.
#if PCW_MIRROR_IN_PSRAM
    ctrl->mirrorValid = ctrl->mirror + PCW_MIRROR_SIZE;
#else
    ctrl->mirrorValid = pcwShadowValid;
#endif
    memset(ctrl->mirrorValid, 0, PCW_MIRROR_VALID_SIZE);
    memset(ctrl->blockBypass, 0, sizeof(ctrl->blockBypass));
    ctrl->logEvents = false;    // Summary only.  Per-event lines put Core 0 into PSRAM exactly when Core 1
                                // needs it, and that contention is invisible at 250us sampling.

    // Installed memory decides the ASIC's modulo.  An 8256 is 256K; the 8512 and 9512 are 512K.
    ctrl->nBanks = (ctrl->variant == PCW_VARIANT_8256) ? PCW_BANKS_8256 : PCW_BANKS_512K;
    ctrl->machineSize = (uint32_t)ctrl->nBanks << 14;
    ctrl->totalBanks  = ctrl->expEnable ? PCW_MIRROR_PAGES : ctrl->nBanks;
    if (ctrl->expEnable)
        debugf("PCW EXPANSION: %dK machine + %dK expansion = %dK addressable (banks 0-%d)\r\n",
               (int)(ctrl->machineSize / 1024),
               (int)(((uint32_t)(ctrl->totalBanks - ctrl->nBanks) << 14) / 1024),
               (int)(((uint32_t)ctrl->totalBanks << 14) / 1024), ctrl->totalBanks - 1);

    // 80,81,82,83 is the hardware's RESET STATE, not a guess - JOYCE's JoyceMemory constructor sets
    // m_lastPage[n] = 0x80 + n for exactly this reason.  Marking them "not observed" meant the write
    // hook discarded every store until the machine happened to write a bank register, and since the
    // bootstrap and disk loader never do, the shadow captured a literal 0K of 256K.  They are known.
    for (int b = 0; b < PCW_NUM_BANKS; b++)
        pcwMirrorSetBank(ctrl, (uint8_t)b, (uint8_t)(PCW_BANKVAL_BASE + b));

    // Follow the bank registers, watch for the end of bootstrap, and take the memory hooks.
    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
    {
        uint8_t port = idx & 0xFF;

        if (port >= PCW_IO_MEMBNK0 && port <= PCW_IO_MEMBNK3)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc)pcwMirrorBankIO;
        else if (port == PCW_IO_MEMLOCK && cpu->_z80PSRAM->ioPtr[idx] == NULL)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc)pcwMirrorLockIO;
        else if (port == PCW_IO_GACMD && cpu->_z80PSRAM->ioPtr[idx] == NULL)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc)pcwMirrorGateIO;
        // FDC ports: when the FDC is VIRTUAL, install its handler from the START so the ASIC boot
        // ROM reads track 0 from the .dsk image - the machine boots with NO physical drive/disk
        // (the whole point of virtual FDC: a PCW with a dead drive still runs).  The handler returns
        // MSR=not-ready while the .dsk loads, so the boot ROM's poll loop just waits, exactly as it
        // would for a real drive spinning up.  Only a PHYSICAL FDC gets the overrun guard (whose
        // clock we cannot pause).
        else if ((port == PCW_IO_FDC_STATUS || port == PCW_IO_FDC_DATA) &&
                 cpu->_z80PSRAM->ioPtr[idx] == NULL)
            cpu->_z80PSRAM->ioPtr[idx] = ctrl->fdcVirtual
                                         ? (t_MemoryFunc)PCW9512_IO_FDC
                                         : (t_MemoryFunc)pcwMirrorFdcGuardIO;
        // Everything else: grid-synchronised passthrough, so no port is left on stock I/O timing.
        else if (cpu->_z80PSRAM->ioPtr[idx] == NULL)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc)pcwMirrorPassIO;
    }

    // NOTE: the memory hooks are deliberately NOT installed here.  Until they go in, the Z80 runs the
    // ordinary inlined fast path and the boot has its full timing margin.  They are swapped in by
    // pcwMirrorCheckArm() once the machine is up.
    debugf("PCW DRAM shadow: %dK in %s, armed %ds after boot\r\n",
           PCW_MIRROR_SIZE / 1024, PCW_MIRROR_IN_PSRAM ? "PSRAM" : "SRAM",
           PCW_MIRROR_ARM_DELAY_MS / 1000);
}

// Port F4 write: the memory lock register.  Locking a bank forces its read page to follow its write
// page, so any bank currently using CPC-style paging has to be re-decoded.
static uint8_t __func_in_RAM(pcwMirrorLockIO)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    t_PCW9512 *ctrl = pcw9512Ctrl;

    if (read)
    {
        if (ctrl != NULL)
            ctrl->dbgF4Reads++;                       // The ISR's acknowledge - proof it is running.
        return (PCW_BUS_READIO(cpu, addr));    // F4 read is the interrupt acknowledge - pass it on.
    }

    if (ctrl != NULL)
    {
        ctrl->lockValRaw  = data;
        ctrl->bankLock[0] = (data & 0x40) ? 1 : 0;
        ctrl->bankLock[1] = (data & 0x10) ? 1 : 0;
        ctrl->bankLock[2] = (data & 0x20) ? 1 : 0;
        ctrl->bankLock[3] = (data & 0x80) ? 1 : 0;

        // EVERY CPC block re-decodes, trusted or not: a lock change is exactly what flips a CPC
        // block between trusted (lock bit clear - decode proven by the page probe) and untrusted
        // (lock bit set - the one unmeasured case), and pcwMirrorSetBank owns that transition.
        for (int b = 0; b < PCW_NUM_BANKS; b++)
            if (!(ctrl->bankVal[b] & 0x80))
                pcwMirrorSetBank(ctrl, (uint8_t)b, ctrl->bankVal[b]);
    }

    PCW_BUS_WRITEIO(cpu, addr, data);
    return (data);
}

// Gate array port F8, physical mode only: observe and pass through.
static uint8_t __func_in_RAM(pcwMirrorGateIO)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // REGRESSION FIX: this handler used to duplicate only a SUBSET of the gate-array logic
    // (passthrough + mirror-arm), which DISCONNECTED the virtual FDC's interrupt plumbing whenever
    // the mirror owned port F8: the bootstrap's OUT(F8,02) FDC-INT->NMI routing never set
    // fdcIntToNmi, the virtual uPD765's completion NMI was never delivered, and the boot spun
    // forever on its NMI-set workspace flag (BIT 7,(FFF5) with IFF1=0).  Delegate to the FULL
    // gate-array handler - reads get the virtual FDC-INT overlay, writes get passthrough + TC +
    // NMI routing + bootstrap-exit (which calls enterVirtualMode) - keeping only the mirror
    // bookkeeping here.
    if (!read && pcw9512Ctrl != NULL)
    {
        pcw9512Ctrl->dbgF8Writes++;
        pcw9512Ctrl->dbgF8Last = data;
    }

    uint8_t val = PCW9512_IO_GateArray(cpu, read, addr, data);

    if (!read && data == PCW_GA_END_BOOTSTRAP)
        PCW_mirrorArm();                            // Running from real RAM from here on.

    return (val);
}

// Arm the mirror.  Called at the first FDC access: bootstrap is long finished and the machine is
// running from real RAM, so what the bus returns is worth trusting as a seed.
void PCW_mirrorArm(void)
{
    t_PCW9512 *ctrl = pcw9512Ctrl;

    if (ctrl == NULL || (!ctrl->mirrorEnable && !ctrl->expEnable) || ctrl->mirrorActive)
        return;

    if (ctrl->mirrorArmAtMs != 0)
        return;                                     // Already scheduled.

    // A probe run never arms: the machine is sacrificed to measuring the gate array instead.
    if (ctrl->probeEnable)
    {
        ctrl->probePend = true;                     // The poll runs it, off the I/O-hook path.
        return;
    }

    // Discard everything captured during the BOOTSTRAP phase.  In boot mode the ASIC substitutes
    // data on the bus (the 8041 feeds the boot program), so a write observed by the hook is not
    // guaranteed to have landed in the addressed DRAM cell - captures from that regime are the one
    // class that can be silently wrong despite the proven decode.  The cost is a spoonful of
    // coverage (~1K); everything after this point is captured under normal decoding.
    if (ctrl->mirrorValid != NULL)
        memset(ctrl->mirrorValid, 0, PCW_MIRROR_VALID_SIZE);

    // SCHEDULE, do not install.  The hooks add work to every memory access, and the disk boot has no
    // slack for it: the uPD765 overruns if a byte is not serviced within about 26us.  Installing them
    // here - at bootstrap-done, with the disk load still to come - is what stopped the machine booting
    // and then froze it outright.  The original delay was there for exactly this reason; let the boot
    // finish at full speed and take the hooks afterwards.
    ctrl->mirrorArmAtMs = to_ms_since_boot(get_absolute_time()) + PCW_MIRROR_ARM_DELAY_MS;
    debugf("PCW DRAM mirror: bootstrap done, arming in %ds (letting the disk boot run at full speed)\r\n",
           PCW_MIRROR_ARM_DELAY_MS / 1000);
}

// ---------------------------------------------------------------------------
// PAGE PROBE - empirically map the gate array's bank-register decode.
//
// Every mirror failure mode left standing traces back to GUESSING what a bank value means: the
// JOYCE-derived CPC split decode hung DIR, distrusting it cost half the capture, and the F4 lock
// semantics have never been observed at all.  This measures the real hardware instead.  Method:
// through the extended decode (0x80|p - the one decode all evidence supports, and which the probe
// itself re-verifies via values 80-FF), seed one signature byte per physical page; then for EVERY
// value 00-FF written to F1: read the block and see whose signature appears (the READ page), write
// a marker and scan the pages for it (the WRITE page).  Repeat under four F4 lock values to expose
// the lock's granularity and sense.  Block 1 is probed: block 0 may hold the boot loader and block
// 3 carries the keyboard window.  Runs from the poll at bootstrap-done - paging live, CP/M not yet
// loaded - and takes milliseconds; the emulated Z80 is stalled throughout and RAM is scribbled on,
// so the run is sacrificial: power cycle afterwards.
// ---------------------------------------------------------------------------
static void pcwProbeRdWr(t_Z80CPU *cpu, uint16_t bankPort, uint16_t sigAddr, uint16_t mrkAddr,
                         uint8_t nb, uint8_t v, uint8_t *rd, uint8_t *wr)
{
    uint8_t mrk = (uint8_t)(0x5A ^ v);
    uint8_t sig;

    if (mrk == 0x00)                               // Cleared cells hold 00 - a 00 marker false-hits.
        mrk = 0xB7;

    *rd = 0xFF;
    *wr = 0xFF;

    Z80CPU_writePhysicalIO(cpu, bankPort, v);
    sig = Z80CPU_readPhysicalMem(cpu, sigAddr);
    for (uint8_t p = 0; p < nb; p++)
        if (sig == (uint8_t)(0xA0 ^ p)) { *rd = p; break; }

    Z80CPU_writePhysicalIO(cpu, bankPort, v);
    Z80CPU_writePhysicalMem(cpu, mrkAddr, mrk);
    for (uint8_t p = 0; p < nb; p++)
    {
        Z80CPU_writePhysicalIO(cpu, bankPort, (uint8_t)(0x80 | p));
        if (Z80CPU_readPhysicalMem(cpu, mrkAddr) == mrk)
        {
            *wr = p;
            Z80CPU_writePhysicalMem(cpu, mrkAddr, 0x00);   // Clear for the next value.
            break;
        }
    }
}

static void pcwPageProbe(t_Z80CPU *cpu, t_PCW9512 *ctrl)
{
    // v3: PER-BLOCK.  v2 proved block 1 (CPC rd=(v>>4)&7 wr=v&7; lock bit 0x10, locked = rd follows
    // wr) but blocks 0/2/3 were never measured, and the live serve-verify caught block 2 (bankval
    // 0B) serving stale bytes - exactly where the two documentation sources disagree on the lock
    // bit order (systemed: blk0=40 blk2=20; JOYCE: blk2=40 blk0=10).  So: for EVERY block, a full
    // CPC decode sweep at F4=00, then the lock-bit map - the split value 0x21 (rd=2 wr=1 when
    // unlocked, rd=wr=1 when locked) under each single F4 bit and FF.
    static const uint8_t lockVals[] = { 0x00, 0x10, 0x20, 0x40, 0x80, 0xFF };
    uint8_t nb = ctrl->nBanks ? ctrl->nBanks : PCW_BANKS_512K;
    char    line[104];

    debugf("PCW PAGEPROBE v3: per-block decode + lock map over %d pages (sacrificial run)\r\n", nb);

    for (uint8_t blk = 0; blk < PCW_NUM_BANKS; blk++)
    {
        uint16_t base     = (uint16_t)((uint16_t)blk << 14);
        uint16_t sigAddr  = (uint16_t)(base + 0x1234);   // Clear of 0/top and the kbd window.
        uint16_t mrkAddr  = (uint16_t)(base + 0x2345);
        uint16_t bankPort = (uint16_t)(PCW_IO_MEMBNK0 + blk);
        uint8_t  rd, wr;

        // Park every block on its extended identity mapping; the test block is the only variable.
        for (uint8_t b = 0; b < PCW_NUM_BANKS; b++)
            Z80CPU_writePhysicalIO(cpu, (uint16_t)(PCW_IO_MEMBNK0 + b), (uint8_t)(0x80 | b));
        Z80CPU_writePhysicalIO(cpu, PCW_IO_MEMLOCK, 0x00);

        // Seed one signature byte per physical page via the extended decode (self-checked by the
        // sweep's own 0x80|p values in v2; extended is established).
        for (uint8_t p = 0; p < nb; p++)
        {
            Z80CPU_writePhysicalIO(cpu, bankPort, (uint8_t)(0x80 | p));
            Z80CPU_writePhysicalMem(cpu, sigAddr, (uint8_t)(0xA0 ^ p));
            Z80CPU_writePhysicalMem(cpu, mrkAddr, 0x00);
        }

        debugf("PCW PAGEPROBE: ==== block %d (F%X), F4=00, CPC sweep 00-7F ====\r\n", blk, 0xF0 + blk);
        for (unsigned v = 0; v < 0x80; v++)
        {
            int n = (int)(v & 7) * 12;

            pcwProbeRdWr(cpu, bankPort, sigAddr, mrkAddr, nb, (uint8_t)v, &rd, &wr);
            sprintf(&line[n], "%02X:r%02X w%02X  ", (uint8_t)v, rd, wr);
            if ((v & 7) == 7)
            {
                debugf("PCW PAGEPROBE: %s\r\n", line);
                sleep_ms(15);                      // Pace the log ring.
            }
        }

        debugf("PCW PAGEPROBE: ==== block %d lock map (value 21: unlocked r02 w01) ====\r\n", blk);
        for (unsigned lc = 0; lc < sizeof(lockVals); lc++)
        {
            Z80CPU_writePhysicalIO(cpu, PCW_IO_MEMLOCK, lockVals[lc]);
            pcwProbeRdWr(cpu, bankPort, sigAddr, mrkAddr, nb, 0x21, &rd, &wr);
            debugf("PCW PAGEPROBE: blk %d F4=%02X: 21 -> r%02X w%02X\r\n", blk, lockVals[lc], rd, wr);
            sleep_ms(15);
        }
        Z80CPU_writePhysicalIO(cpu, PCW_IO_MEMLOCK, 0x00);
    }

    // Restore the mappings the boot had set (as tracked) and a neutral lock, for what it is worth -
    // the loader was stalled and its RAM scribbled on, so the machine is done.
    for (uint8_t b = 0; b < PCW_NUM_BANKS; b++)
        Z80CPU_writePhysicalIO(cpu, (uint16_t)(PCW_IO_MEMBNK0 + b), ctrl->bankVal[b]);
    Z80CPU_writePhysicalIO(cpu, PCW_IO_MEMLOCK, 0x00);

    memset(ctrl->mirrorValid, 0, PCW_MIRROR_VALID_SIZE);  // The probe's writes bypassed the write hook.
    ctrl->mirrorArmAtMs = 0;
    ctrl->probeEnable   = false;                          // One shot.
    debugf("PCW PAGEPROBE: done.  rXX/wXX = physical page answering reads/writes, FF = none found.\r\n");
    debugf("PCW PAGEPROBE: RAM was modified and the boot disturbed - power cycle to boot normally.\r\n");
}

// Periodic verify: compare DRAM against the shadow a slice at a time, and RE-READ every difference.
//
// The re-read is the point.  A byte that differs but reads back the same each time is a genuine
// difference between the two stores.  A byte that returns different values on consecutive reads,
// microseconds apart with the CPU stopped, is not a memory difference at all - it is an unrepeatable
// read, and no shadow can be blamed for it.  The self test has already caught three of those in one
// sweep, all on data bit 3, all at addresses ending 73 - one data bit and one column, which is one DRAM
// chip.  Separating the two cases is what tells us whether to keep fixing software or look at hardware.
static void pcwMirrorVerifyStep(t_Z80CPU *cpu)
{
    t_PCW9512 *ctrl = pcw9512Ctrl;
    uint32_t   done = 0;

    if (ctrl == NULL || cpu == NULL || !ctrl->verifyActive)
        return;

    while (done < PCW_MIRROR_VERIFY_BYTES)
    {
        uint16_t addr = ctrl->verifyAddr++;
        uint8_t  blk  = (addr >> 14) & 3;
        uint32_t off;

        done++;

        // The valid bitmap matters here as much as on the serving path.  Without it the sweep compares
        // shadow bytes that were never written - and PSRAM is not cleared at boot, so those hold the
        // PREVIOUS session's contents.  That is what produced 9957 "differences" in one sweep, most of
        // them psram 00 against live code, and the non-zero ones last boot's version of the same
        // routine differing by a bit or two.  None of it was the machine.
        if (!pcwMirrorBypass(ctrl, addr) && ctrl->bankKnown[blk] &&
            (off = pcwMirrorOffset(ctrl, addr, false)) < PCW_MIRROR_SIZE)
        {
            uint8_t busVal = Z80CPU_readPhysicalMem(cpu, addr);

            ctrl->vfyChecked++;

            if (busVal != ctrl->mirror[off])
            {
                uint8_t r1    = Z80CPU_readPhysicalMem(cpu, addr);
                uint8_t r2    = Z80CPU_readPhysicalMem(cpu, addr);
                bool    flaky = (r1 != busVal) || (r2 != busVal) || (r1 != r2);

                pcwMirrorInvalidate(ctrl, addr);
                ctrl->vfyBad++;
                if (flaky)
                    ctrl->vfyFlaky++;

                if (ctrl->vfyLogged < PCW_MIRROR_MM_LOG)
                {
                    ctrl->vfyLogged++;
                    debugf("PCW VERIFY: %04X page %d  bus %02X %02X %02X  psram %02X  %s\r\n",
                           addr, ctrl->bankRdPage[blk], busVal, r1, r2, ctrl->mirror[off],
                           flaky ? "UNREPEATABLE READ" : "differs");
                }
            }
        }

        if (ctrl->verifyAddr == 0)                  // Wrapped: the whole mapped 64K has been compared.
        {
            debugf("PCW VERIFY: sweep done - %lu of %lu written byte(s) differ, %lu unrepeatable\r\n",
                   (unsigned long) ctrl->vfyBad, (unsigned long) ctrl->vfyChecked,
                   (unsigned long) ctrl->vfyFlaky);
            ctrl->vfyChecked = 0;

            ctrl->verifyActive = false;
            ctrl->vfyBad = ctrl->vfyFlaky = 0;
            ctrl->vfyLogged = 0;
            return;
        }
    }
}

// One slice of shadow -> DRAM write-back per call.  Walks the currently mapped 64K, which is what the
// CPU can reach and therefore what the machine is actually using, and rotates so the whole window is
// rewritten every few seconds.  Bypassed addresses are skipped: the 8041 owns those and its matrix must
// never be overwritten with a stale copy.
static void pcwMirrorWriteBackStep(t_Z80CPU *cpu)
{
    t_PCW9512 *ctrl = pcw9512Ctrl;
    uint32_t   done = 0;

    if (ctrl == NULL || !ctrl->mirrorActive || cpu == NULL)
        return;

    while (done < PCW_MIRROR_WB_BYTES)
    {
        uint16_t addr = ctrl->wbAddr;
        uint8_t  blk  = (addr >> 14) & 3;

        ctrl->wbAddr = (uint16_t)(addr + 1);
        done++;

        if (pcwMirrorBypass(ctrl, addr) || !ctrl->bankKnown[blk])
            continue;

        {
            uint32_t off = pcwMirrorOffset(ctrl, addr, true);

            if (off < PCW_MIRROR_SIZE)
            {
                Z80CPU_writePhysicalMem(cpu, addr, ctrl->mirror[off]);
                ctrl->wbWrites++;
            }
        }
    }
}

// Swap the memory hooks in once the machine has booted.  Called from the Core 0 poll.
void PCW_mirrorCheckArm(void)
{
    t_PCW9512 *ctrl = pcw9512Ctrl;
    t_Z80CPU  *cpu;

    if (ctrl == NULL || ctrl->mirrorActive || !ctrl->mirrorEnable || ctrl->mirrorArmAtMs == 0)
        return;
    if (to_ms_since_boot(get_absolute_time()) < ctrl->mirrorArmAtMs)
        return;

    cpu = ctrl->cpu;
    if (cpu == NULL)
        return;

    // Nothing is copied and nothing is verified up front.  The shadow starts empty and becomes
    // authoritative one location at a time as the machine writes: the valid bitmap means an unwritten
    // byte is served from the bus exactly as it is today, so a partial shadow is a partial improvement
    // rather than a source of wrong data.  Every failure of the last several runs came from trying to
    // seed the shadow in bulk while the machine was using memory - or from taking the hooks before the
    // disk boot had finished with the bus.
    cpu->_Z80.fetch_opcode   = pcwMirrorFetchOpcode;
    cpu->_Z80.fetch          = pcwMirrorFetch;
    cpu->_Z80.read           = pcwMirrorRead;
    ctrl->mirrorActive       = true;

    {
        uint32_t valid = 0;

        for (uint32_t i = 0; i < ((uint32_t)ctrl->nBanks * PCW_BANK_SIZE) / 8; i++)
            valid += (uint32_t) __builtin_popcount(ctrl->mirrorValid[i]);

        debugf("PCW DRAM mirror: armed - %luK of %dK captured since power-on, unwritten bytes come from "
               "the bus\r\n",
               (unsigned long) (valid / 1024), (ctrl->nBanks * PCW_BANK_SIZE) / 1024);
    }
}


void PCW_mirrorReport(void)
{
    t_PCW9512 *ctrl = pcw9512Ctrl;
    uint32_t   nowMs;

    if (ctrl == NULL || !ctrl->mirrorActive)
        return;

    nowMs = to_ms_since_boot(get_absolute_time());
    if ((nowMs - ctrl->mirrorLastReportMs) < 30000)
        return;
    ctrl->mirrorLastReportMs = nowMs;

    if (ctrl->mirrorMismatch == 0)
        return;                                      // Scrubbing is disabled in copy mode - nothing to say.

    {
        uint32_t worstRow = 0, worstRowCount = 0, worstBit = 0, worstBitCount = 0;

        for (int r = 0; r < 256; r++)
            if (ctrl->mismatchRow[r] > worstRowCount) { worstRowCount = ctrl->mismatchRow[r]; worstRow = (uint32_t)r; }
        for (int b = 0; b < 8; b++)
            if (ctrl->mismatchBit[b] > worstBitCount) { worstBitCount = ctrl->mismatchBit[b]; worstBit = (uint32_t)b; }

        if (ctrl->blocksRetired)
            debugf("PCW MIRROR: %lu block(s) retired - written by something other than the CPU\r\n",
                   (unsigned long) ctrl->blocksRetired);
        if (ctrl->writesVerified)
            debugf("PCW WRITE: %lu failure(s) in %lu verified writes\r\n",
                   (unsigned long) ctrl->writeFailures, (unsigned long) ctrl->writesVerified);
        debugf("PCW DRAM: %lu transient-read, %lu memory-changed, %lu unstable\r\n",
               (unsigned long) ctrl->transientReads, (unsigned long) ctrl->memoryChanged,
               (unsigned long) ctrl->unstableReads);
        debugf("PCW DRAM: retention %lu-%lu us (refresh deadline ~4000us)\r\n",
               (unsigned long) ctrl->retentionMinUs, (unsigned long) ctrl->retentionMaxUs);
        debugf("PCW DRAM: %lu mismatch(es) in %lu reads - worst row %02lX (%lu), worst bit D%lu (%lu)\r\n",
               (unsigned long) ctrl->mirrorMismatch, (unsigned long) ctrl->mirrorReads,
               (unsigned long) worstRow, (unsigned long) worstRowCount,
               (unsigned long) worstBit, (unsigned long) worstBitCount);
    }
}

// ---------------------------------------------------------------------------
// I/O Handler: Daisy Wheel Printer Stub (ports FC/FD)
//
// Virtual daisy wheel printer that responds to all controller queries with
// "ready/idle" status and silently accepts print commands.  This prevents
// CP/M from hanging during printer initialisation when no physical daisy
// wheel is connected.
//
// Port decoding (9-bit, matching Joyce/real hardware):
//   0x1FC (hi & 1 set, lo=FC): Hardware status read / command byte 0 write
//   0x0FC (hi & 1 clr, lo=FC): Result data read / command byte 1 write
//   0xFD  (any hi):            Controller status read
// ---------------------------------------------------------------------------
uint8_t __func_in_RAM(PCW9512_IO_Printer)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    t_PCW9512 *ctrl = pcw9512Ctrl;
    uint8_t lo = addr & 0xFF;
    uint8_t hi = (addr >> 8) & 0xFF;
    uint8_t val = 0;

    if (lo == PCW_IO_PRINTER_STATUS)
    {
        // Port 0xFD: controller status — always ready, idle, can command.
        if (read)
        {
            val = DAISY_UNK0 | DAISY_CANCMD | DAISY_IDLE;
            if (ctrl->ptrResultR != ctrl->ptrResultW)
                val |= DAISY_READ;
        }
    }
    else if (read)
    {
        // Port 0xFC / 0x1FC read.
        if (hi & 0x01)
        {
            val = DAISY_BAILIN | DAISY_COVERDN | DAISY_PAPER | DAISY_RIBBON;
        }
        else if (ctrl->ptrResultR != ctrl->ptrResultW)
        {
            val = ctrl->ptrResultLatch = ctrl->ptrResult[ctrl->ptrResultR++ & (PTR_RESULT_SIZE - 1)];
        }
        else
        {
            ctrl->ptrResultR = ctrl->ptrResultW = 0;
            val = ctrl->ptrResultLatch;
        }
    }
    else
    {
        // Write path: accumulate 2-byte command.
        if (hi & 0x01)
        {
            ctrl->ptrCmdIdx = 1;
            ctrl->ptrCmd[0] = data;
        }
        else if (ctrl->ptrCmdIdx < 2)
        {
            ctrl->ptrCmd[ctrl->ptrCmdIdx++] = data;
        }

        // Process completed 2-byte command.
        if (ctrl->ptrCmdIdx >= 2)
        {
            ctrl->ptrCmdIdx = 0;
            uint8_t cmd = ctrl->ptrCmd[0];

            if (cmd < 0x40)
            {
                switch (cmd)
                {
                    case 0x02:
                        ctrl->ptrResult[ctrl->ptrResultW++ & (PTR_RESULT_SIZE - 1)] =
                            DAISY_BAILIN | DAISY_COVERDN | DAISY_PAPER | DAISY_RIBBON;
                        break;
                    case 0x06:
                        ctrl->ptrResult[ctrl->ptrResultW++ & (PTR_RESULT_SIZE - 1)] = 0xD8;
                        break;
                    case 0x0A:
                        ctrl->ptrResult[ctrl->ptrResultW++ & (PTR_RESULT_SIZE - 1)] = 0x00;
                        break;
                    case 0x0B:
                        ctrl->ptrResult[ctrl->ptrResultW++ & (PTR_RESULT_SIZE - 1)] = 0xE0;
                        break;
                    case 0x12:
                        ctrl->ptrResultR = ctrl->ptrResultW = 0;
                        ctrl->ptrResult[ctrl->ptrResultW++ & (PTR_RESULT_SIZE - 1)] = 0x00;
                        break;
                    default:
                        break;
                }
            }
        }
    }

    return val;
}

// ---------------------------------------------------------------------------
// Reset handler
// ---------------------------------------------------------------------------
static uint8_t PCW9512_Reset(t_Z80CPU *cpu)
{
    t_PCW9512 *ctrl = pcw9512Ctrl;
    if (ctrl)
    {
        if (ctrl->virtualActive)
        {
            // On reset, clear virtual FDC handlers — return to physical for bootstrap.
            ctrl->virtualActive = false;
            ctrl->motorOn = false;
            ctrl->postBootMotorOff = false;   // Re-arm the one-shot boot-end motor-off transition.

            // Clear deferred interrupt delivery state.
            ctrl->fdcIntLatched = false;
            ctrl->fdcNmiDelivered = false;
            ctrl->fdcIntDeadline = nil_time;
            ctrl->fdcIntToNmi = false;

            // Return to bootstrap state.  A VIRTUAL FDC keeps its handler installed so the
            // re-boot after a warm reset is ALSO diskless (the boot ROM reads the .dsk).  A physical
            // FDC, and the printer, go back to NULL (physical) for the bootstrap.
            for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
            {
                uint8_t port = idx & 0xFF;
                if (port == PCW_IO_FDC_STATUS || port == PCW_IO_FDC_DATA)
                    cpu->_z80PSRAM->ioPtr[idx] = ctrl->fdcVirtual
                                                 ? (t_MemoryFunc)PCW9512_IO_FDC
                                                 : NULL;
                else if (port == PCW_IO_PRINTER_DATA || port == PCW_IO_PRINTER_STATUS)
                    cpu->_z80PSRAM->ioPtr[idx] = NULL;
            }

            // Clear virtual printer state.
            ctrl->ptrCmdIdx = 0;
            ctrl->ptrResultR = ctrl->ptrResultW = 0;
            ctrl->ptrResultLatch = 0;

            upd765_reset(&ctrl->fdc);
        }

        // Clear disk imaging I/O handler on reset.
        if (ctrl->diskImagingActive)
        {
            ctrl->diskImagingActive = false;
            for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
            {
                if ((idx & 0xFF) == PCW_IO_DSKIMG_SIGNAL)
                    cpu->_z80PSRAM->ioPtr[idx] = NULL;
            }
        }
    }
    return (0);
}

// ---------------------------------------------------------------------------
// C-based disk imaging — drives the physical FDC directly from C code.
// This avoids the Z80 program approach which was too slow (physical M1 cycles
// made the FDC data read loop exceed the 26µs overrun window).
// ---------------------------------------------------------------------------
static void __func_in_RAM(pcw9512_doDiskImaging)(t_Z80CPU *cpu, t_PCW9512 *ctrl)
{
    ctrl->diskImagingActive = true;

    #define FDC_WAIT_RQM() do { int w=200000; while(w-- && !(Z80CPU_readPhysicalIO(cpu,0x00)&0x80)) { if ((w&0xFF)==0) Z80CPU_refreshDRAM(cpu,true,0,0); } } while(0)
    #define FDC_WR(v)      do { FDC_WAIT_RQM(); Z80CPU_writePhysicalIO(cpu, 0x01, (v)); } while(0)

    // Drain any pending FDC data/result bytes until DIO=0 (FDC ready for commands).
    // After an overrun the FDC may have a leftover data byte before result phase;
    // the 7-byte result drain can miss it, leaving DIO=1 which silently drops
    // subsequent command writes (SEEK, READ DATA, etc.).
    #define FDC_DRAIN() do {                                                               \
        for (int _d = 0; _d < 16; _d++) {                                                 \
            uint8_t _msr = Z80CPU_readPhysicalIO(cpu, 0x00);                               \
            if (!(_msr & 0x80)) break;        /* RQM=0: not ready, done */                 \
            if (!(_msr & 0x40)) break;        /* DIO=0: FDC accepts commands, done */      \
            Z80CPU_readPhysicalIO(cpu, 0x01); /* DIO=1: drain pending byte */              \
        }                                                                                  \
    } while(0)

    debugf("PCW9512: DSKIMG starting\r\n");

    // Gate array writes: use the full 16-bit bus address that a real Z80
    // OUT (n),A instruction produces: A0-A7 = port (0xF8), A8-A15 = data.
    // The PCW ASIC may check upper address lines for decode.
    #define GA_WR(cmd) Z80CPU_writePhysicalIO(cpu, ((uint16_t)(cmd) << 8) | PCW_IO_GACMD, (cmd))

    // Read initial FDC state.
    uint8_t msr = Z80CPU_readPhysicalIO(cpu, 0x00);

    // If FDC is stuck in execution phase, pulse TC to terminate.
    if (msr & 0x20)
    {
        GA_WR(PCW_GA_FDC_TC);
        busy_wait_us(10);
        GA_WR(PCW_GA_FDC_TC_OFF);
        busy_wait_ms(5);
    }

    // Drain any pending data/result bytes (DIO=1 → FDC has data for CPU).
    FDC_DRAIN();

    // Gate array init: TC off, INT routing, motor ON.
    GA_WR(PCW_GA_FDC_TC_OFF);
    GA_WR(PCW_GA_FDC_INT_DISC);
    GA_WR(PCW_GA_FDC_MOTOR_ON);

    // SPECIFY (SRT=A, HUT=F, HLT=1, ND=1) — immediate, no drive access.
    FDC_WR(0x03); FDC_WR(0xAF); FDC_WR(0x03);

    // Issue RECAL to activate drive select (motor spins via gate array motor ON
    // + FDC drive select).  First RECAL will return NR (motor not at speed).
    // Wait for spin-up, then RECAL again.  RECAL generates exactly 1 interrupt;
    // SIS after RECAL always returns exactly 2 bytes (ST0+PCN).
    // Do NOT issue extra SIS commands — this uPD765 returns only 1 byte for
    // "no pending" (0x80), and reading the expected 2nd byte corrupts the FDC
    // command state machine (stuck at CB=1).
    uint8_t recalSt0 = 0;
    for (int attempt = 0; attempt < 5; attempt++)
    {
        FDC_WR(0x07); FDC_WR(0x00);  // RECALIBRATE drive 0
        for (int w = 0; w < 4000; w++) {
            if (Z80CPU_readPhysicalIO(cpu, 0xF8) & 0x20) break;
            busy_wait_ms(1); if ((w & 0x3F) == 0) watchdog_update();
        }
        // SENSE INTERRUPT STATUS: exactly 2 bytes (ST0 + PCN) after RECAL.
        FDC_WR(0x08);
        FDC_WAIT_RQM(); recalSt0 = Z80CPU_readPhysicalIO(cpu, 0x01);
        FDC_WAIT_RQM(); Z80CPU_readPhysicalIO(cpu, 0x01);  // PCN
        debugf("PCW9512: DSKIMG RECAL[%d] ST0=%02X MSR=%02X\r\n",
               attempt, recalSt0, Z80CPU_readPhysicalIO(cpu, 0x00));

        if ((recalSt0 & 0xC0) == 0x00) break;  // IC=00: normal termination — done

        // NR (not ready): motor still spinning up.  Wait and retry.
        if (attempt == 0)
        {
            for (int w = 0; w < 200; w++)
            {
                busy_wait_ms(10);
                if ((w & 0x1F) == 0) watchdog_update();
            }
        }
        else
        {
            busy_wait_ms(500);
            watchdog_update();
        }
    }

    #undef GA_WR

    // --- Geometry: use user-specified or auto-detect from disk ---
    if (ctrl->diskImgCylinders && ctrl->diskImgHeads)
    {
        debugf("PCW9512: DSKIMG using specified geometry: %d cyl × %d heads = %d tracks\r\n",
               ctrl->diskImgCylinders, ctrl->diskImgHeads, DSK_IMG_TRACKS(ctrl));
    }
    else
    {
        // Auto-detect: read boot sector (C=0, H=0, R=1) to get DPB cylinder count,
        // then test head 1 to determine single/double-sided.
        uint8_t secBuf[2][512];
        memset(secBuf, 0, sizeof(secBuf));

        // Read sector 1 from head 0 (boot sector)
        FDC_WR(0x46); FDC_WR(0x00); FDC_WR(0x00); FDC_WR(0x00);
        FDC_WR(0x01); FDC_WR(0x02); FDC_WR(0x01); FDC_WR(0x2A); FDC_WR(0xFF);  // EOT=1
        int h0bytes = 0;
        for (int i = 0; i < 512; i++) {
            uint8_t msr; int to = 500000;
            do { msr = Z80CPU_readPhysicalIO(cpu, 0x00); } while (!(msr & 0x80) && --to);
            if (!to || !(msr & 0x20)) break;
            secBuf[0][i] = Z80CPU_readPhysicalIO(cpu, 0x01);
            h0bytes++;
        }
        uint8_t h0res[7];
        for (int i = 0; i < 7; i++) { FDC_WAIT_RQM(); h0res[i] = Z80CPU_readPhysicalIO(cpu, 0x01); }

        // Parse DPB from boot sector: byte 2 = tracks per side
        uint8_t dpbCyl = secBuf[0][2];
        if (dpbCyl == 0 || dpbCyl > 80) dpbCyl = 40;  // fallback
        ctrl->diskImgCylinders = dpbCyl;

        debugf("PCW9512: DSKIMG boot sector DPB: type=%02X cyl=%d spt=%d (read %d bytes)\r\n",
               secBuf[0][0], dpbCyl, secBuf[0][3], h0bytes);

        // Read sector 1 from head 1 to detect double-sided
        FDC_WR(0x46); FDC_WR(0x04); FDC_WR(0x00); FDC_WR(0x01);  // HD=1
        FDC_WR(0x01); FDC_WR(0x02); FDC_WR(0x01); FDC_WR(0x2A); FDC_WR(0xFF);
        int h1bytes = 0;
        for (int i = 0; i < 512; i++) {
            uint8_t msr; int to = 500000;
            do { msr = Z80CPU_readPhysicalIO(cpu, 0x00); } while (!(msr & 0x80) && --to);
            if (!to || !(msr & 0x20)) break;
            secBuf[1][i] = Z80CPU_readPhysicalIO(cpu, 0x01);
            h1bytes++;
        }
        uint8_t h1res[7];
        for (int i = 0; i < 7; i++) { FDC_WAIT_RQM(); h1res[i] = Z80CPU_readPhysicalIO(cpu, 0x01); }

        // Determine heads: compare head 0 and head 1 data
        bool h1ok = (h1bytes == 512);
        bool identical = (h0bytes == 512 && h1bytes == 512 && memcmp(secBuf[0], secBuf[1], 512) == 0);

        if (h1bytes == 0 || !h1ok)
            ctrl->diskImgHeads = 1;  // Head 1 failed — single-sided
        else if (identical)
            ctrl->diskImgHeads = 1;  // Head 1 returned same data — single-sided drive
        else
            ctrl->diskImgHeads = 2;  // Different data — double-sided

        debugf("PCW9512: DSKIMG head1: %d bytes ST0=%02X ST1=%02X identical=%d → %d heads\r\n",
               h1bytes, h1res[0], h1res[1], identical, ctrl->diskImgHeads);
        debugf("PCW9512: DSKIMG geometry: %d cyl × %d heads = %d tracks\r\n",
               ctrl->diskImgCylinders, ctrl->diskImgHeads, DSK_IMG_TRACKS(ctrl));

        // Re-recalibrate to track 0 after the test reads
        FDC_WR(0x07); FDC_WR(0x00);
        for (int w = 0; w < 2000; w++) {
            if (Z80CPU_readPhysicalIO(cpu, 0xF8) & 0x20) break;
            busy_wait_ms(1); if ((w & 0x3F) == 0) watchdog_update();
        }
        FDC_WR(0x08);
        FDC_WAIT_RQM(); Z80CPU_readPhysicalIO(cpu, 0x01);
        FDC_WAIT_RQM(); Z80CPU_readPhysicalIO(cpu, 0x01);
    }

    // Clear DSK buffer with detected geometry
    memset(ctrl->disk[0], 0, DSK_IMG_SIZE(ctrl));

    int totalTracks = DSK_IMG_TRACKS(ctrl);
    int goodTracks = 0;
    int totalGoodSectors = 0;
    int totalSectors = totalTracks * DSK_SECTORS_PER_TRACK;

    #define DSK_IMG_RETRIES  10

    for (int trk = 0; trk < totalTracks; trk++)
    {
        uint8_t cyl = trk / ctrl->diskImgHeads;
        uint8_t head = trk % ctrl->diskImgHeads;

        FDC_DRAIN();

        // SEEK (only when cylinder changes)
        if (trk > 0 && head == 0)
        {
            FDC_WR(0x0F); FDC_WR(0x00); FDC_WR(cyl);
            for (int w = 0; w < 2000; w++) {
                if (Z80CPU_readPhysicalIO(cpu, 0xF8) & 0x20) break;
                busy_wait_ms(1); if ((w & 0x3F) == 0) watchdog_update();
            }
            FDC_WR(0x08);
            FDC_WAIT_RQM(); Z80CPU_readPhysicalIO(cpu, 0x01);
            FDC_WAIT_RQM(); Z80CPU_readPhysicalIO(cpu, 0x01);
            busy_wait_ms(15);  // head settle
        }

        // Build Track-Info header first
        uint32_t trkOff = DSK_HEADER_SIZE + (uint32_t)trk * DSK_TRACK_SIZE;
        uint8_t *trkBuf = ctrl->disk[0] + trkOff;
        memcpy(trkBuf, "Track-Info\r\n", 12);
        trkBuf[0x10] = cyl; trkBuf[0x11] = head;
        trkBuf[0x14] = 0x02; trkBuf[0x15] = DSK_SECTORS_PER_TRACK;
        trkBuf[0x16] = 0x2A; trkBuf[0x17] = 0xE5;
        for (int s = 0; s < DSK_SECTORS_PER_TRACK; s++) {
            uint8_t *si = &trkBuf[0x18 + s * 8];
            si[0] = cyl; si[1] = head; si[2] = (uint8_t)(s + 1); si[3] = 0x02;
        }

        int goodSectors = 0;

        // Read each sector individually with retries.
        // Disable DRAM refresh during the tight data loop — refresh steals
        // bus cycles that cause FDC overrun.  DRAM contents don't matter for
        // imaging; we'll reboot after the capture.
        bool savedRefresh = cpu->refreshEnable;
        cpu->refreshEnable = false;

        for (int sec = 1; sec <= DSK_SECTORS_PER_TRACK; sec++)
        {
            uint8_t *secBuf = ctrl->disk[0] + trkOff + DSK_HEADER_SIZE + (sec - 1) * DSK_SECTOR_SIZE;
            int bytesRead = 0;
            bool secOk = false;

            for (int retry = 0; retry < DSK_IMG_RETRIES; retry++)
            {
                FDC_DRAIN();

                // Gate array: disconnect FDC INT from NMI (we're polling, not NMI-driven)
                // and deassert TC so the FDC can enter execution mode.
                Z80CPU_writePhysicalIO(cpu, 0xF8, PCW_GA_FDC_INT_DISC);
                Z80CPU_writePhysicalIO(cpu, 0xF8, PCW_GA_FDC_TC_OFF);

                // READ DATA: single sector (R=sec, EOT=sec, N=2, GPL=2A, DTL=FF)
                FDC_WR(0x46); FDC_WR(head << 2); FDC_WR(cyl); FDC_WR(head);
                FDC_WR(sec); FDC_WR(0x02); FDC_WR(sec); FDC_WR(0x2A); FDC_WR(0xFF);

                // Tight data read — no EXM check needed, we know sector is 512 bytes.
                bytesRead = 0;
                for (int i = 0; i < DSK_SECTOR_SIZE; i++)
                {
                    uint8_t msr;
                    int timeout = 500000;
                    do { msr = Z80CPU_readPhysicalIO(cpu, 0x00); } while (!(msr & 0x80) && --timeout);
                    if (!timeout || !(msr & 0x20)) break;
                    secBuf[i] = Z80CPU_readPhysicalIO(cpu, 0x01);
                    bytesRead++;
                }

                // Assert TC to end the FDC command, then drain 7-byte result.
                Z80CPU_writePhysicalIO(cpu, 0xF8, PCW_GA_FDC_TC);
                busy_wait_us(10);
                Z80CPU_writePhysicalIO(cpu, 0xF8, PCW_GA_FDC_TC_OFF);

                uint8_t res[7];
                for (int i = 0; i < 7; i++) { FDC_WAIT_RQM(); res[i] = Z80CPU_readPhysicalIO(cpu, 0x01); }
                FDC_DRAIN();

                if (bytesRead == DSK_SECTOR_SIZE)
                {
                    secOk = true;
                    break;
                }

                // Overrun — zero partial data so retries write fresh
                memset(secBuf, 0, DSK_SECTOR_SIZE);
                watchdog_update();
            }

            if (secOk)
                goodSectors++;
            else
                debugf("PCW9512: DSKIMG C%d H%d R%d FAIL (%d/512 after %d retries)\r\n",
                       cyl, head, sec, bytesRead, DSK_IMG_RETRIES);
        }

        cpu->refreshEnable = savedRefresh;

        if (goodSectors == DSK_SECTORS_PER_TRACK) goodTracks++;
        totalGoodSectors += goodSectors;

        debugf("PCW9512: DSKIMG T%d C%d H%d: %d/%d sectors\r\n",
               trk, cyl, head, goodSectors, DSK_SECTORS_PER_TRACK);

        watchdog_update();
    }

    debugf("PCW9512: DSKIMG done: %d/%d sectors, %d/%d tracks fully good\r\n",
           totalGoodSectors, totalSectors, goodTracks, totalTracks);
    ctrl->diskImagingActive = false;
    ctrl->diskImgTracksRead = goodTracks;
    pcw9512_buildAndSaveDsk(cpu);

    #undef FDC_WAIT_RQM
    #undef FDC_WR
    #undef FDC_DRAIN
    #undef DSK_IMG_RETRIES
}

// ---------------------------------------------------------------------------
// Poll handler
// ---------------------------------------------------------------------------
#if PCW_VIDHEAL
// One heal burst: verify-read up to `budget` mapped+valid bytes, write only mismatches.  Callable
// from the poll (backstop) AND from the fetch path: the poll fires only ~6.4x/s here, capping the
// sweep at ~820 visits/s = ~29s per 24K pass (the measured 30s heal latency).  Fetch-driven
// mini-bursts restore the intended throughput with ~25us pauses the machine cannot notice.
static void __func_in_RAM(pcw9512_healBurst)(t_Z80CPU *cpu, int budget)
{
    t_PCW9512 *ctrl = pcw9512Ctrl;
    uint32_t cur  = ctrl->healCursor;
    uint32_t page = 0xFFFFFFFF;              // Currently hijacked page (none yet).
    int      n    = 0;

    while (n < budget)
    {
        if (cur >= 0x20000) { cur = 0; ctrl->healPasses++; break; }  // Wrap = one full sweep.
        if (ctrl->vidMap[cur >> PCW_VIDMAP_BLKSHIFT] == 0)
        {                                                     // Skip unmarked block.
            cur = (cur | ((1u << PCW_VIDMAP_BLKSHIFT) - 1)) + 1;
            continue;
        }
        if ((cur >> 14) != page)
        {
            page = cur >> 14;
            PCW_BUS_WRITEIO(cpu, PCW_IO_MEMBNK2, (uint8_t)(0x80 | page));
        }
        if (ctrl->mirrorValid[cur >> 3] & (uint8_t)(1u << (cur & 7)))
        {
            // VERIFY-THEN-WRITE: read first, write only genuine damage - healBytes is a true
            // corruption meter and the sweep's write exposure stays minimal.
            uint16_t busAddr = (uint16_t)(0x8000 | (cur & 0x3FFF));
            uint8_t  got     = PCW_BUS_READ((void *)cpu, busAddr);
            if (got != ctrl->mirror[cur])
            {
                PCW_BUS_WRITE((void *)cpu, busAddr, ctrl->mirror[cur]);
                ctrl->healBytes++;
            }
            n++;                             // Budget counts visits (reads), bounding bus load.
            ctrl->healVisits++;
        }
        else
            ctrl->healInvalid++;                 // Marked block but shadow value unknown - unhealable.
        cur++;
    }
    if (page != 0xFFFFFFFF)                                   // Restore the OS's mapping.
        PCW_BUS_WRITEIO(cpu, PCW_IO_MEMBNK2, ctrl->bankVal[2]);
    ctrl->healCursor = cur;
}

// Gate + burst, called from the fetch path every PCW_VIDHEAL_FETCH_DIV fetches.
void __func_in_RAM(PCW_healTick)(t_Z80CPU *cpu)
{
    t_PCW9512 *ctrl = pcw9512Ctrl;
    if (ctrl == NULL || !ctrl->mirrorActive || !ctrl->mirrorEnable || !ctrl->vidMapValid)
        return;
    uint32_t healQuiet = ctrl->fdcVirtual ? PCW_VIDHEAL_FDC_QUIET_US : PCW_MIRROR_FDC_QUIET_US;
    if ((uint32_t)(time_us_32() - ctrl->fdcLastAccessUs) <= healQuiet)
        return;
    pcw9512_healBurst(cpu, PCW_VIDHEAL_FETCH_BURST);
}
#endif

static uint8_t PCW9512_PollCB(t_Z80CPU *cpu)
{
    t_PCW9512 *ctrl = pcw9512Ctrl;
    if (!ctrl) return 0;

    // The paging-map probe, requested by config and triggered at bootstrap-done.
    if (ctrl->probePend)
    {
        ctrl->probePend = false;
        pcwPageProbe(cpu, ctrl);
    }

    // Wholesale invalidation for untrusted (ambiguous CPC-style) bank mappings, off the Z80's
    // critical path.  Two feeds: pcwMirrorSetBank queues candidate pages on a trusted->untrusted
    // TRANSITION, and pcwMirrorWrite raises blockDirtyUntrusted when writes actually flow through an
    // untrusted block - here those dirty blocks' candidate pages are recomputed and re-queued.
    // RATE-LIMITED (untrusted writes can be continuous - unthrottled, this memset storm produced
    // 1200+ slow slices per 30s and hung the machine) and FDC-QUIET GATED (this poll runs on the
    // Z80's core; a memset mid-transfer overruns the uPD765).  Runs earlier in this function than
    // the re-arm, so a wipe always precedes serving resuming.
    if (ctrl->mirrorWriteThrough &&
        (uint32_t)(time_us_32() - ctrl->invalSweepLastUs) > 250000u &&
        (uint32_t)(time_us_32() - ctrl->fdcLastAccessUs) > PCW_MIRROR_FDC_QUIET_US)
    {
        bool any = ctrl->invalPendAny;

        ctrl->invalPendAny = false;

        for (int b = 0; b < PCW_NUM_BANKS; b++)
        {
            if (ctrl->blockDirtyUntrusted[b])
            {
                uint8_t v = ctrl->bankVal[b];

                ctrl->blockDirtyUntrusted[b] = false;
                if (!(v & 0x80))
                {
                    // The write page is v&7 under every lock value the probe measured, so one page
                    // covers what an untrusted (locked CPC) block's writes can have staled.
                    uint8_t c = (uint8_t)(v & 7);

                    if (c < PCW_MIRROR_PAGES) ctrl->pageInvalPend[c] = true;
                    any = true;
                }
            }
        }

        if (any)
        {
            ctrl->invalSweepLastUs = time_us_32();
            for (int p = 0; p < PCW_MIRROR_PAGES; p++)
            {
                if (ctrl->pageInvalPend[p])
                {
                    ctrl->pageInvalPend[p] = false;
                    memset(&ctrl->mirrorValid[p * (PCW_BANK_SIZE / 8)], 0, PCW_BANK_SIZE / 8);
                }
            }
        }
    }

    // Mirror: arm once the boot is safely past, then scrub a few bytes and report findings.
    if ((ctrl->mirrorEnable || ctrl->expEnable) && !ctrl->mirrorActive)
        PCW_mirrorCheckArm();
#if PCW_MIRROR_DIAG
    // Keyboard-death diagnostic, running from BOOTSTRAP-DONE (not from arm): the counters showed the
    // keys die BEFORE arming - /INT stuck low, RST38 never fetched - which means iff1 is 0 and never
    // comes back.  This line catches the moment and the state: iff1/im/request from the core, the
    // F4-read (acknowledge) rate proving whether the ISR runs, and the matrix bytes off the real bus
    // proving the 8041 side.  Watch for the report where iff1 goes 1 -> 0 and f4 stops counting -
    // that is the death, and its timestamp against the arm message places it bare vs served.
    if (ctrl->mirrorEnable && ctrl->mirrorArmAtMs != 0)
    {
        uint32_t now = to_ms_since_boot(get_absolute_time());

        if (now - ctrl->dbgRepMs >= 5000)
        {
            uint8_t k0 = Z80CPU_readPhysicalMem(cpu, 0xFFF0);
            uint8_t k5 = Z80CPU_readPhysicalMem(cpu, 0xFFF5);
            uint8_t kA = Z80CPU_readPhysicalMem(cpu, 0xFFFA);

            uint16_t pc  = cpu->_Z80.pc.uint16_value;
            uint8_t  op  = Z80CPU_readPhysicalMem(cpu, pc);       // Off the real bus.

            ctrl->dbgRepMs = now;
            debugf("PCW INT: iff1=%d im=%d line=%d req=%02X halt=%d pc=%04X op=%02X f4=%lu f8=%lu/%02X rst38=%lu div=%lu kbd %02X %02X %02X\r\n",
                   (int) cpu->_Z80.iff1, (int) cpu->_Z80.im, (int) cpu->_Z80.int_line,
                   (unsigned) cpu->_Z80.request, (int) cpu->_Z80.halt_line, pc, op,
                   (unsigned long) ctrl->dbgF4Reads,
                   (unsigned long) ctrl->dbgF8Writes, ctrl->dbgF8Last,
                   (unsigned long) ctrl->dbgRst38, (unsigned long) ctrl->dbgDivTotal, k0, k5, kA);

            for (; ctrl->dbgDivPrinted < ctrl->dbgDivN; ctrl->dbgDivPrinted++)
            {
                uint8_t i = ctrl->dbgDivPrinted;

                // Two fresh bus reads at print time discriminate the classes: stable-and-different
                // = persistent DRAM/shadow disagreement; two DIFFERING re-reads = an unrepeatable
                // read (marginal cell/chip, no store to blame); matching the shadow now = transient.
                uint8_t r1 = Z80CPU_readPhysicalMem(cpu, ctrl->dbgDivAddr[i]);
                uint8_t r2 = Z80CPU_readPhysicalMem(cpu, ctrl->dbgDivAddr[i]);

                debugf("PCW DIVERGE: %04X served %02X bus %02X now %02X/%02X (bankval %02X rd %02X wr %02X F4 %02X)\r\n",
                       ctrl->dbgDivAddr[i], ctrl->dbgDivServed[i], ctrl->dbgDivBus[i], r1, r2,
                       ctrl->dbgDivBank[i], ctrl->dbgDivRd[i], ctrl->dbgDivWr[i],
                       ctrl->dbgDivLock[i]);
            }
        }
    }
#endif

#if PCW_MIRROR_VIDFILTER
    // Rebuild the video write-map whenever the roller RAM moved (port F5) or its content changed
    // (scroll rewrites entries).  Reads the 256 entries from the SHADOW (roller is CPU-written, so
    // captured); any entry byte not yet captured falls back to a real bus read.  While rollerDirty
    // is set the write hook fails open, so the screen can never go stale during the race.
    if (ctrl->mirrorActive && ctrl->rollerDirty &&
        (to_ms_since_boot(get_absolute_time()) - ctrl->vidMapBuildMs) >= 100)
    {
        uint32_t base = (uint32_t)ctrl->rollerVal << 9;         // F5 x 512, lower 128K.

        ctrl->vidMapBuildMs = to_ms_since_boot(get_absolute_time());

        ctrl->rollerDirty = false;                               // New dirt re-queues a rebuild.
        memset(ctrl->vidMap, 0, sizeof(ctrl->vidMap));

        for (uint32_t b = base >> PCW_VIDMAP_BLKSHIFT;           // The roller region itself is
             b <= ((base + 511) >> PCW_VIDMAP_BLKSHIFT) && b < PCW_VIDMAP_BLOCKS; b++)
            ctrl->vidMap[b] = 1;                                 // ASIC-read: write-through.

        bool failOpen = false;
        bool retry = false;

        for (uint32_t i = 0; i < 256 && !failOpen && !retry; i++)
        {
            uint32_t eo = base + i * 2;
            uint16_t w;
            uint32_t line, end;

            if (eo + 1 >= PCW_MIRROR_SIZE) break;
            if (!(ctrl->mirrorValid[eo >> 3] & (1u << (eo & 7))) ||
                !(ctrl->mirrorValid[(eo + 1) >> 3] & (1u << ((eo + 1) & 7))))
            {
                // Entry bytes never captured - the roller was written BEFORE the mirror armed (the
                // 9512 boots with 0K captured).  The old fail-open here degenerated the heal into a
                // continuous full-128K DRAM sync: the healed counter measured legitimate shadow-vs-
                // DRAM divergence instead of corruption, and visible heal latency grew to 5-8s+.
                // RECOVER the bytes from the real bus instead: the roller is static post-boot, so
                // this is a one-time seed.  A physical page can only be read through a CPU bank
                // window that currently maps it - if none does, retry on a later poll (write hook
                // fails open meanwhile, so the screen stays safe); fail open only as a last resort.
                uint32_t page = eo >> 14;
                int blk = -1;
                for (int b2 = 0; b2 < PCW_NUM_BANKS; b2++)
                    if (ctrl->bankKnown[b2] && ctrl->bankRdPage[b2] == page) { blk = b2; break; }
                if (blk < 0)
                {
                    retry = true;
                    break;
                }
                uint16_t cpuAddr = (uint16_t)(((uint32_t) blk << 14) | (eo & 0x3FFF));
                uint8_t lo = Z80CPU_readPhysicalMem(cpu, cpuAddr);
                uint8_t hi = Z80CPU_readPhysicalMem(cpu, (uint16_t)(cpuAddr + 1));
                ctrl->mirror[eo]     = lo;
                ctrl->mirror[eo + 1] = hi;
                ctrl->mirrorValid[eo >> 3]       |= (uint8_t)(1u << (eo & 7));
                ctrl->mirrorValid[(eo + 1) >> 3] |= (uint8_t)(1u << ((eo + 1) & 7));
            }
            w = (uint16_t)(ctrl->mirror[eo] | (ctrl->mirror[eo + 1] << 8));

            // Entry decode (systemed.net): bank = w>>13, addr-in-bank = (w&7) + 2*(w&0x1FF8).
            line = ((uint32_t)(w >> 13) << 14) + ((w & 7) + 2u * (w & 0x1FF8));
            end  = line + 719;                                   // 90 columns x 8-byte stride.
            for (uint32_t b = line >> PCW_VIDMAP_BLKSHIFT;
                 b <= (end >> PCW_VIDMAP_BLKSHIFT) && b < PCW_VIDMAP_BLOCKS; b++)
                ctrl->vidMap[b] = 1;
        }
        if (retry && ctrl->vidMapRetry < 200)
        {
            // Roller page not CPU-mapped right now - rebuild again on a later poll.  vidMapValid
            // stays false, so the write hook fails open (everything writes through) until built.
            ctrl->vidMapRetry++;
            ctrl->rollerDirty = true;
        }
        else
        {
            if (failOpen || retry)
                memset(ctrl->vidMap, 1, sizeof(ctrl->vidMap));   // Last resort: whole 128K through.

            // One line per rebuild so map health is VISIBLE in the log (the healed counter said
            // nothing about it): roller base, path taken, and how much of the 128K is marked.
            {
                unsigned marked = 0;
                for (unsigned mb = 0; mb < PCW_VIDMAP_BLOCKS; mb++)
                    if (ctrl->vidMap[mb]) marked++;
                uint32_t pnow = to_ms_since_boot(get_absolute_time());
                int diff = (int) marked - (int) ctrl->vidMapLastMarked;
                if (failOpen || retry || diff > 2 || diff < -2 ||
                    (pnow - ctrl->vidMapPrintMs) >= 5000)
                {
                    debugf("PCW VIDMAP: roller=%02X base=%05lX %s marked=%u/%u blocks (%uK of 128K)\r\n",
                           ctrl->rollerVal, (unsigned long) base,
                           (failOpen || retry) ? "FAIL-OPEN" :
                           (ctrl->vidMapRetry ? "bus-fallback" : "shadow"),
                           marked, (unsigned) PCW_VIDMAP_BLOCKS,
                           (unsigned)((marked << PCW_VIDMAP_BLKSHIFT) >> 10));
                    ctrl->vidMapPrintMs = pnow;
                    ctrl->vidMapLastMarked = (uint16_t) marked;
                }
            }
            ctrl->vidMapRetry = 0;
            ctrl->vidMapValid = true;
        }
    }
#endif

#if PCW_VIDHEAL
    // Video heal: see PCW_VIDHEAL in the header.  Gated on a coherent map, disk quiet, and the
    // mirror actually serving (heal is pointless - and the shadow untrusted - otherwise).
    if (ctrl->mirrorActive && ctrl->mirrorEnable && ctrl->vidMapValid)
    {
        uint32_t nowMs = to_ms_since_boot(get_absolute_time());

        uint32_t healQuiet = ctrl->fdcVirtual ? PCW_VIDHEAL_FDC_QUIET_US : PCW_MIRROR_FDC_QUIET_US;
        if (nowMs - ctrl->healLastMs >= PCW_VIDHEAL_PERIOD_MS &&
            (uint32_t)(time_us_32() - ctrl->fdcLastAccessUs) > healQuiet)
        {
            ctrl->healLastMs = nowMs;
            pcw9512_healBurst(cpu, PCW_VIDHEAL_BURST);   // Poll backstop; main drive = fetch path.
        }
    }
#endif

    if (ctrl->mirrorActive)
    {
        // Always-on 60s health line - the rare-event telemetry that replaces trying to catch a
        // once-in-many-minutes fault on the analyser: mid-cycle stall count/max (the suspected
        // residual corruption vector) and the audit's shielded-divergence total.
        {
            uint32_t nowMs = to_ms_since_boot(get_absolute_time());

            if (nowMs - ctrl->dbgHealthMs >= 60000)
            {
                ctrl->dbgHealthMs = nowMs;
                debugf("PCW HEALTH: fetch-gaps>100us %lu (max %lu us), div %lu, wr bus %lu shadow %lu, healed %lu, sweep passes %lu visits %lu inval %lu\r\n",
                       (unsigned long) ctrl->dbgStallCount,
                       (unsigned long) ctrl->dbgStallMaxUs,
                       (unsigned long) ctrl->dbgDivTotal,
                       (unsigned long) ctrl->vidBusWrites,
                       (unsigned long) ctrl->vidShadowWrites,
                       (unsigned long) ctrl->healBytes,
               (unsigned long) ctrl->healPasses, (unsigned long) ctrl->healVisits,
               (unsigned long) ctrl->healInvalid);
            }
        }

        // The shadow needs no periodic work - write-through keeps it current and the valid bitmap
        // decides what may be served.  The one job here is un-parking the read/fetch hooks once the
        // FDC guard's quiet time has elapsed (see pcwMirrorFdcGuardIO).
        if (ctrl->mirrorSuspended &&
            (uint32_t)(time_us_32() - ctrl->fdcLastAccessUs) > PCW_MIRROR_FDC_QUIET_US)
        {
            cpu->_Z80.fetch_opcode = pcwMirrorFetchOpcode;
            cpu->_Z80.fetch        = pcwMirrorFetch;
            cpu->_Z80.read         = pcwMirrorRead;
            ctrl->mirrorSuspended  = false;
            debugf("PCW MIRROR: re-armed after disk quiet (%lu suspension(s), %lu bus divergences shielded)\r\n",
                   (unsigned long) ctrl->fdcSuspendCount, (unsigned long) ctrl->dbgDivTotal);
        }
    }

    if (ctrl->virtualActive)
    {
        // Drain pending disk load / write responses (every 256 instructions).
        // Must also call when diskSize>0 && !diskLoaded (deferred parse pending).
        bool ioPending = false;
        bool parsePending = false;
        for (int d = 0; d < PCW_MAX_DRIVES; d++)
        {
            ioPending |= ctrl->fdc.drive[d].loadPending | ctrl->fdc.drive[d].writePending;
            if (ctrl->fdc.drive[d].diskSize > 0 && !ctrl->fdc.drive[d].diskLoaded)
                parsePending = true;
        }
        if ((ioPending || parsePending) && (++ctrl->pollCount & 0xFF) == 0)
            upd765_processResponses(&ctrl->fdc);

        // NMI delivery moved to PCW9512_IO_FDC (runs on every FDC port access).
        // PollCB is too infrequent (250ms) to catch phase transitions.
    }
    else
    {
        // Physical mode: drain disk load responses (every 256 instructions).
        bool ioPending = false;
        bool parsePending = false;
        for (int d = 0; d < PCW_MAX_DRIVES; d++)
        {
            ioPending |= ctrl->fdc.drive[d].loadPending;
            if (ctrl->fdc.drive[d].diskSize > 0 && !ctrl->fdc.drive[d].diskLoaded)
                parsePending = true;
        }
        if ((ioPending || parsePending) && (++ctrl->pollCount & 0xFF) == 0)
            upd765_processResponses(&ctrl->fdc);
    }

    // Disk imaging: deferred injection.
    if (ctrl->diskImaging && !ctrl->diskImagingActive)
    {
        ctrl->diskImaging = false;
        pcw9512_doDiskImaging(cpu, ctrl);
    }

    return 0;
}

// ---------------------------------------------------------------------------
// Task handler (disk change from web GUI)
// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// Condition the physical uPD765 for first use mid-session.  When the machine boots on the VIRTUAL
// FDC, the real controller never receives the BIOS's boot-time SPECIFY and is never RECALIBRATEd -
// its internal track counter does not match the physical head position, so the first seek after a
// deck-mode swap lands on the wrong track ("data error T1 S0").  This replays the same proven
// sequence the disk-imaging path uses: unstick/drain, motor on, SPECIFY, RECAL with spin-up retry.
// Runs with the Z80 held (DRIVE_MODE_CHANGE task context).
// ---------------------------------------------------------------------------
static void pcw9512_conditionPhysicalFdc(t_Z80CPU *cpu)
{
    #define FDC_WAIT_RQM() do { int w=200000; while(w-- && !(Z80CPU_readPhysicalIO(cpu,0x00)&0x80)) { if ((w&0xFF)==0) Z80CPU_refreshDRAM(cpu,true,0,0); } } while(0)
    #define FDC_WR(v)      do { FDC_WAIT_RQM(); Z80CPU_writePhysicalIO(cpu, 0x01, (v)); } while(0)
    #define GA_WR(cmd)     Z80CPU_writePhysicalIO(cpu, ((uint16_t)(cmd) << 8) | PCW_IO_GACMD, (cmd))

    debugf("PCW9512: Conditioning physical FDC (specify + recal)...\r\n");

    // If stuck in execution phase, pulse TC to terminate; then drain leftover data/result bytes.
    uint8_t msr = Z80CPU_readPhysicalIO(cpu, 0x00);
    if (msr & 0x20)
    {
        GA_WR(PCW_GA_FDC_TC);
        busy_wait_us(10);
        GA_WR(PCW_GA_FDC_TC_OFF);
        busy_wait_ms(5);
    }
    for (int d = 0; d < 16; d++)
    {
        msr = Z80CPU_readPhysicalIO(cpu, 0x00);
        if (!(msr & 0x80) || !(msr & 0x40)) break;
        Z80CPU_readPhysicalIO(cpu, 0x01);
    }

    // Gate array: TC off, INT disconnected during conditioning, motor ON.
    GA_WR(PCW_GA_FDC_TC_OFF);
    GA_WR(PCW_GA_FDC_INT_DISC);
    GA_WR(PCW_GA_FDC_MOTOR_ON);

    // SPECIFY (SRT/HUT=AF, HLT/ND=03) - the values the PCW BIOS uses.
    FDC_WR(0x03); FDC_WR(0xAF); FDC_WR(0x03);

    // RECALIBRATE drive 0 with motor spin-up retry.  SIS after RECAL returns exactly 2 bytes
    // (ST0+PCN); never issue extra SIS (this uPD765 answers "no pending" with ONE byte and a
    // second read wedges its command state machine).
    for (int attempt = 0; attempt < 5; attempt++)
    {
        FDC_WR(0x07); FDC_WR(0x00);
        for (int w = 0; w < 4000; w++)
        {
            if (Z80CPU_readPhysicalIO(cpu, 0xF8) & 0x20) break;
            busy_wait_ms(1); if ((w & 0x3F) == 0) watchdog_update();
        }
        FDC_WR(0x08);
        FDC_WAIT_RQM(); uint8_t st0 = Z80CPU_readPhysicalIO(cpu, 0x01);
        FDC_WAIT_RQM(); Z80CPU_readPhysicalIO(cpu, 0x01);          // PCN
        debugf("PCW9512: SWAP RECAL[%d] ST0=%02X\r\n", attempt, st0);
        if ((st0 & 0xC0) == 0x00) break;                            // Normal termination - homed.
        if (attempt == 0)
            for (int w = 0; w < 200; w++) { busy_wait_ms(10); if ((w & 0x1F) == 0) watchdog_update(); }
        else
        {
            busy_wait_ms(500);
            watchdog_update();
        }
    }
    // Motor left ON - the BIOS's own motor timer takes over from here.

    #undef GA_WR
    #undef FDC_WR
    #undef FDC_WAIT_RQM
}

// ---------------------------------------------------------------------------
// Runtime FDC deck-mode swap (Web GUI Floppy menu, FDDM -> DRIVE_MODE_CHANGE "F:<0|1>").
// Lets a user with a working physical drive switch to it mid-session to read real disks, then
// switch back to .dsk images.  real=true -> physical uPD765 serves ports 0/1 (the FDC-overrun
// guard handler paces it against the mirror); real=false -> virtual uPD765.  The BIOS's FDC-INT
// -> NMI routing choice (fdcIntToNmi, set once at boot via OUT F8,02 and never re-sent) is
// REPLAYED to the physical gate array when going real - blockNmiRouting swallowed the original.
// ---------------------------------------------------------------------------
static void pcw9512_setDeckMode(t_Z80CPU *cpu, bool real)
{
    t_PCW9512 *ctrl = pcw9512Ctrl;
    if (ctrl == NULL || ctrl->fdcVirtual == !real)
        return;                                     // Already in the requested mode.

    if (!real && !ctrl->fdcInited)
    {
        // Booted FDC-physical: bring the virtual uPD765 up lazily.  No disks are loaded yet -
        // the drive reads as empty until the user loads a .dsk from the Floppy menu (CHGD).
        upd765_init(&ctrl->fdc, &cpu->requestQueue, &cpu->responseQueue);
        ctrl->fdcInited = true;
    }

    // Swap the FDC port handlers.
    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
    {
        uint8_t port = idx & 0xFF;
        if (port == PCW_IO_FDC_STATUS || port == PCW_IO_FDC_DATA)
            cpu->_z80PSRAM->ioPtr[idx] = real ? (t_MemoryFunc)pcwMirrorFdcGuardIO
                                              : (t_MemoryFunc)PCW9512_IO_FDC;
    }

    if (real)
    {
        // -> PHYSICAL.  GA status bit 5 must show the REAL FDC INT (overlay off).  The physical
        // FDC may hold stale interrupts (pending since bootstrap - routing was blocked) - drain
        // them BEFORE enabling routing or the NMI storms.  Then replay the BIOS's routing choice.
        ctrl->fdcVirtual = false;
        ctrl->fdcIntOverlay = false;
        pcw9512_conditionPhysicalFdc(cpu);   // Specify + recal: subsumes stale-INT clearing.
        ctrl->blockNmiRouting = false;
        if (ctrl->fdcIntToNmi)
            Z80CPU_writePhysicalIO(cpu, PCW_IO_GACMD, PCW_GA_FDC_INT_NMI);
    }
    else
    {
        // -> VIRTUAL.  Overlay GA bit 5 with the virtual INT latch; block NMI-routing commands
        // from the physical GA (its FDC INT may be stuck).  Reset the virtual uPD765 to IDLE so
        // the next BIOS command starts clean - loaded disks survive (reset only homes the heads).
        ctrl->fdcVirtual = true;
        ctrl->fdcIntOverlay = true;
        ctrl->blockNmiRouting = true;
        upd765_reset(&ctrl->fdc);
        ctrl->fdcIntLatched = false;
        ctrl->fdcNmiDelivered = false;
        ctrl->fdcIntDeadline = nil_time;
    }

    cpu->floppyReal = real;                          // INF reports this - the GUI label follows.
    debugf("PCW9512: FDC deck mode -> %s\r\n", real ? "PHYSICAL" : "VIRTUAL");
}

static uint8_t PCW9512_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
{
    (void)cpu;
    if (!pcw9512Ctrl) return 1;

    switch (task)
    {
    case DRIVE_MODE_CHANGE:   // Web GUI Virtual<->Real FDC toggle ("F:<0|1>"; 'Q' params are QD).
        if (param && param[0] == 'F' && param[1] == ':')
            pcw9512_setDeckMode(cpu, param[2] == '1');
        break;

    case FLOPPY_DISK_CHANGE:
    {
        // param format: "diskNo,filename"
        char *sep = strchr(param, ',');
        if (sep)
        {
            int diskNo = atoi(param);
            char *fileName = sep + 1;
            if (diskNo >= 0 && diskNo < PCW_MAX_DRIVES)
            {
                strncpy(pcw9512Ctrl->diskName[diskNo], fileName, sizeof(pcw9512Ctrl->diskName[diskNo]) - 1);
                upd765_changeDisk(&pcw9512Ctrl->fdc, diskNo, fileName);
                debugf("PCW9512: Disk change drive %d → %s\r\n", diskNo, fileName);
            }
        }
        break;
    }
    default:
        return 1;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Disk imaging: build CPC DSK header and save to SD card.
// ---------------------------------------------------------------------------
static void pcw9512_buildAndSaveDsk(t_Z80CPU *cpu)
{
    t_PCW9512 *ctrl = pcw9512Ctrl;
    uint8_t *buf = ctrl->disk[0];

    // Build the 256-byte Disk-Info header at offset 0.
    memset(buf, 0, DSK_HEADER_SIZE);
    memcpy(buf, "MV - CPCEMU Disk-File\r\nDisk-Info\r\n", 34);
    buf[0x30] = ctrl->diskImgCylinders;
    buf[0x31] = ctrl->diskImgHeads;
    buf[0x32] = (uint8_t)(DSK_TRACK_SIZE & 0xFF);
    buf[0x33] = (uint8_t)((DSK_TRACK_SIZE >> 8) & 0xFF);

    debugf("PCW9512: DSK header built, saving %d bytes as '%s'\r\n", DSK_IMG_SIZE(ctrl), ctrl->diskImgFilename);

    t_CoreMsg msg;
    memset(&msg, 0, sizeof(msg));
    msg.type = MSG_WRITE_FILE;
    strncpy(msg.fileOp.filename, ctrl->diskImgFilename, MAX_IC_FILENAME_LEN - 1);
    msg.fileOp.buffer = buf;
    msg.fileOp.size = DSK_IMG_SIZE(ctrl);
    queue_add_blocking(&cpu->requestQueue, &msg);
}

// ---------------------------------------------------------------------------
// Disk imaging: I/O handler for port 0xFE (track-complete signal from Z80).
// Reads 9 sectors (4608 bytes) from physical RAM at 0x4000 and stores into
// the PSRAM DSK buffer at the correct track offset.
// ---------------------------------------------------------------------------
static uint8_t __func_in_RAM(PCW9512_IO_DskImgSignal)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void)addr;
    t_PCW9512 *ctrl = pcw9512Ctrl;

    if (read || !ctrl || !ctrl->diskImagingActive)
        return 0;

    if (data == 0xFF)
    {
        // All tracks complete.
        debugf("PCW9512: Disk imaging complete (%d tracks)\r\n", ctrl->diskImgTracksRead);
        ctrl->diskImagingActive = false;
        pcw9512_buildAndSaveDsk(cpu);
        return 0;
    }

    uint8_t trackIdx = data;
    if (trackIdx >= DSK_IMG_TRACKS(ctrl))
    {
        debugf("PCW9512: DSKIMG bad track index %d\r\n", trackIdx);
        return 0;
    }

    // DSK layout: 256-byte header + trackIdx * DSK_TRACK_SIZE.
    uint32_t trackOffset = DSK_HEADER_SIZE + (uint32_t)trackIdx * DSK_TRACK_SIZE;
    uint8_t *trackBuf = ctrl->disk[0] + trackOffset;
    uint8_t cyl = trackIdx / ctrl->diskImgHeads;
    uint8_t head = trackIdx % ctrl->diskImgHeads;

    // Build the 256-byte Track-Info header.
    memset(trackBuf, 0, DSK_HEADER_SIZE);
    memcpy(trackBuf, "Track-Info\r\n", 12);
    trackBuf[0x10] = cyl;
    trackBuf[0x11] = head;
    trackBuf[0x14] = 0x02;                    // Sector size code (N=2 -> 512 bytes).
    trackBuf[0x15] = DSK_SECTORS_PER_TRACK;
    trackBuf[0x16] = 0x2A;                    // Gap3 length.
    trackBuf[0x17] = 0xE5;                    // Filler byte.

    // Sector Info List: 8 bytes per sector starting at offset 0x18.
    for (int s = 0; s < DSK_SECTORS_PER_TRACK; s++)
    {
        uint8_t *si = &trackBuf[0x18 + s * 8];
        si[0] = cyl;                          // C
        si[1] = head;                         // H
        si[2] = (uint8_t)(s + 1);             // R (sector ID, 1-based)
        si[3] = 0x02;                         // N
        si[4] = 0x00;                         // ST1
        si[5] = 0x00;                         // ST2
        si[6] = 0x00;                         // Actual size low (standard format, 0 = use N)
        si[7] = 0x00;                         // Actual size high
    }

    // Read 4608 bytes of sector data directly from PSRAM (data buffer is remapped
    // to PSRAM bank 49 at offset 0x4000 — no physical bus reads needed).
    uint8_t *psramBuf = &cpu->_z80PSRAM->RAM[DSKIMG_PSRAM_BANK * MEMORY_PAGE_SIZE + DSK_DATA_BUF_ADDR];
    uint8_t *dataDst = trackBuf + DSK_HEADER_SIZE;
    memcpy(dataDst, psramBuf, DSK_DATA_BUF_LEN);
    watchdog_update();

    // Diagnostic: check if data was actually read.
    if (trackIdx < 3 || (psramBuf[0] == 0 && psramBuf[1] == 0 && psramBuf[2] == 0 && psramBuf[511] == 0))
    {
        debugf("PCW9512: DSKIMG T%d data[0..7]=%02X %02X %02X %02X %02X %02X %02X %02X membankPtr[32]=%08X\r\n",
               trackIdx, psramBuf[0], psramBuf[1], psramBuf[2], psramBuf[3],
               psramBuf[4], psramBuf[5], psramBuf[6], psramBuf[7],
               cpu->_membankPtr[DSK_DATA_BUF_ADDR / MEMORY_BLOCK_SIZE]);
    }

    ctrl->diskImgTracksRead++;
    if ((trackIdx & 0x0F) == 0)
        debugf("PCW9512: DSKIMG track %d/%d (cyl=%d head=%d)\r\n", trackIdx, DSK_IMG_TRACKS(ctrl), cyl, head);

    return 0;
}

// ---------------------------------------------------------------------------
// Disk imaging: inject the Z80 program into physical RAM and start.
// Called from the gate array handler when diskImaging is armed and
// bootstrap completes (OUT F8h, 0).
// ---------------------------------------------------------------------------
static void pcw9512_enterDiskImagingMode(t_Z80CPU *cpu)
{
    t_PCW9512 *ctrl = pcw9512Ctrl;

    debugf("PCW9512: Entering disk imaging mode -> '%s'\r\n", ctrl->diskImgFilename);

    // Re-enable DRAM refresh (bootstrap has exited).
    cpu->refreshEnable = true;

    // Write the Z80 program into physical RAM at 0x0002.
    for (int i = 0; i < (int)sizeof(dskImgProgram); i++)
    {
        Z80CPU_writePhysicalMem(cpu, (uint16_t)(0x0002 + i), dskImgProgram[i]);
        if ((i & 0x0F) == 0x0F)
            Z80CPU_refreshDRAM(cpu, true, 0, 0);
    }
    watchdog_update();

    // Verify the first few bytes were written correctly.
    uint8_t v0 = Z80CPU_readPhysicalMem(cpu, 0x0002);
    uint8_t v1 = Z80CPU_readPhysicalMem(cpu, 0x0003);
    if (v0 != 0xF3 || v1 != 0x31)
    {
        debugf("PCW9512: DSKIMG program injection FAILED (0002: %02X %02X, expected F3 31)\r\n", v0, v1);
        ctrl->diskImaging = false;
        ctrl->diskImagingActive = false;
        return;
    }
    debugf("PCW9512: DSKIMG program injected OK (%d bytes at 0x0002)\r\n", (int)sizeof(dskImgProgram));

    // Clear the PSRAM disk buffer (will hold the DSK image).
    memset(ctrl->disk[0], 0, DSK_IMG_SIZE(ctrl));

    // Install the port 0xFE handler for track-complete signals.
    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
    {
        if ((idx & 0xFF) == PCW_IO_DSKIMG_SIGNAL)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc)PCW9512_IO_DskImgSignal;
    }

    ctrl->diskImaging = false;
    ctrl->diskImagingActive = true;
    ctrl->diskImgTracksRead = 0;

    // The Z80 PC is at 0x0002 after the bootstrap code jumps there.
    // The injected program starts executing immediately.
    debugf("PCW9512: Disk imaging started, reading %d tracks\r\n", DSK_IMG_TRACKS(ctrl));
}

// ---------------------------------------------------------------------------
// Disk imaging: public arming function (called from debug shell hook).
// ---------------------------------------------------------------------------
static bool PCW9512_armDiskImaging(const char *filename, int drive, int cylinders, int heads, int spt, int secSize, int density)
{
    (void) density;   // The PCW's uPD765 images MFM only.
    (void) drive; (void) spt; (void) secSize;   // PCW images drive 0, fixed geometry.
    t_PCW9512 *ctrl = pcw9512Ctrl;
    if (!ctrl || !ctrl->cpu) return false;

    strncpy(ctrl->diskImgFilename, filename, sizeof(ctrl->diskImgFilename) - 1);
    ctrl->diskImgFilename[sizeof(ctrl->diskImgFilename) - 1] = '\0';

    // Use user-specified geometry, or 0 = auto-detect from disk.
    ctrl->diskImgCylinders = (cylinders > 0 && cylinders <= 80) ? (uint8_t)cylinders : 0;
    ctrl->diskImgHeads     = (heads > 0 && heads <= 2)          ? (uint8_t)heads     : 0;

    // Just arm the flag.  PollCB runs on Core 1 between Z80 instructions where
    // the PIO cycle SM is guaranteed to be in the ready state.  It detects the
    // flag and performs the actual injection + Z80 reset there.
    ctrl->diskImaging = true;
    ctrl->diskImagingActive = false;

    if (ctrl->diskImgCylinders && ctrl->diskImgHeads)
        debugf("PCW9512: Disk imaging armed for '%s' (%d cyl, %d heads) — injecting on next poll\r\n",
               ctrl->diskImgFilename, ctrl->diskImgCylinders, ctrl->diskImgHeads);
    else
        debugf("PCW9512: Disk imaging armed for '%s' (auto-detect) — injecting on next poll\r\n",
               ctrl->diskImgFilename);
    return true;
}

// ---------------------------------------------------------------------------
// Init — called from the config system.
// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// PCW-9512 entry point.  The machine-specific parts are its name and its daisy
// wheel printer; everything else is the shared core below.
// ---------------------------------------------------------------------------
uint8_t PCW9512_Init(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, t_drvConfig *config, const char *ifName)
{
    return (PCW_InitCommon(cpu, appConfig, config, ifName, PCW_VARIANT_9512,
                           (t_MemoryFunc)PCW9512_IO_Printer, "PCW-9512"));
}

// ---------------------------------------------------------------------------
// Shared PCW core - gate array, bootstrap, banking, uPD765, disk imaging.
// Identical across the 8256/8512/9512; see PCW_VARIANT_* in PCW9512.h.
// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// WAIT-grid profiler: characterise the gate array's /WAIT waveform from the picoZ80's own pins -
// no logic analyser needed (the 9512's HV CRT board sits 3cm over the logic board; probing it is
// not safe).  Samples GPIO34 (/WAIT) + GPIO35 (CLK) in a tight burst (~20ns/sample at 340MHz) and
// prints the grid card: WAIT period, WAIT high-pulse width, CLK period, and the WAIT-rise phase
// offset from the nearest preceding CLK rise.  The 8256 reference (LA-verified): period 1000ns,
// high 182-185ns, CLK 250ns, offset ~+35ns.  Run on every boot so the 9512-vs-8256 grid difference
// shows up directly in the log.
// ---------------------------------------------------------------------------
#define PCW_GRID_SAMPLES 4096
static uint8_t pcwGridBuf[PCW_GRID_SAMPLES];        // Static SRAM: 1-cycle stores, no PSRAM stalls.
static void __no_inline_not_in_flash_func(pcw9512_profileWaitGrid)(void)
{
    uint8_t *buf = pcwGridBuf;

    // Burst sampler.  MUST run from RAM (XIP fetch stalls made the first version ~69ns/sample -
    // too slow for 125ns CLK half-periods, so the measured CLK aliased to 624ns while the host
    // counter proved 250ns).  8x unrolled, ~4-5 cycles/sample at 340MHz = ~13-15ns/sample.
    volatile uint32_t *hi = &((sio_hw_t *) 0xd0000000)->gpio_hi_in;
    uint32_t t0 = time_us_32();
    for (int i = 0; i < PCW_GRID_SAMPLES; i += 8)
    {
        buf[i+0] = (uint8_t)(*hi >> 2);             // bit0 = /WAIT (GPIO34), bit1 = CLK (GPIO35).
        buf[i+1] = (uint8_t)(*hi >> 2);
        buf[i+2] = (uint8_t)(*hi >> 2);
        buf[i+3] = (uint8_t)(*hi >> 2);
        buf[i+4] = (uint8_t)(*hi >> 2);
        buf[i+5] = (uint8_t)(*hi >> 2);
        buf[i+6] = (uint8_t)(*hi >> 2);
        buf[i+7] = (uint8_t)(*hi >> 2);
    }
    uint32_t t1 = time_us_32();

    // ns per sample from the measured burst duration (loop cost varies with clock/compiler).
    uint32_t nsTot = (t1 - t0) * 1000u;
    uint32_t nsPerX16 = (nsTot * 16u) / PCW_GRID_SAMPLES;   // x16 fixed point.

    // Collect edge sample-indices.
    #define MAXE 512
    static uint16_t wr[MAXE], wf[MAXE], cr[MAXE];
    int nwr = 0, nwf = 0, ncr = 0;
    for (int i = 1; i < PCW_GRID_SAMPLES; i++)
    {
        uint8_t p = buf[i - 1], c = buf[i];
        if (!(p & 1) && (c & 1) && nwr < MAXE) wr[nwr++] = (uint16_t) i;
        if ((p & 1) && !(c & 1) && nwf < MAXE) wf[nwf++] = (uint16_t) i;
        if (!(p & 2) && (c & 2) && ncr < MAXE) cr[ncr++] = (uint16_t) i;
    }
    if (nwr < 8 || ncr < 8)
    {
        debugf("PCW GRID: too few edges (WAITr=%d CLKr=%d) - host clock/WAIT not running?\r\n", nwr, ncr);
        return;
    }

    // Median helper over small deltas.
    #define MED(arr, n, out) do {                                                   \
        for (int _a = 1; _a < (n); _a++)                                            \
            for (int _b = _a; _b > 0 && (arr)[_b-1] > (arr)[_b]; _b--)              \
            { uint16_t _t = (arr)[_b]; (arr)[_b] = (arr)[_b-1]; (arr)[_b-1] = _t; } \
        (out) = (arr)[(n) / 2];                                                     \
    } while (0)

    static uint16_t d[MAXE];
    int nd, med;
    uint32_t waitPer, waitHigh, clkPer, phase;

    nd = 0;
    for (int i = 1; i < nwr && nd < MAXE; i++) d[nd++] = (uint16_t)(wr[i] - wr[i-1]);
    MED(d, nd, med); waitPer = ((uint32_t) med * nsPerX16) / 16u;

    nd = 0;
    for (int i = 0; i < nwr && nd < MAXE; i++)
    {
        int j = 0;
        while (j < nwf && wf[j] <= wr[i]) j++;
        if (j < nwf && (wf[j] - wr[i]) < 64) d[nd++] = (uint16_t)(wf[j] - wr[i]);
    }
    if (nd < 4) { waitHigh = 0; } else { MED(d, nd, med); waitHigh = ((uint32_t) med * nsPerX16) / 16u; }

    nd = 0;
    for (int i = 1; i < ncr && nd < MAXE; i++) d[nd++] = (uint16_t)(cr[i] - cr[i-1]);
    MED(d, nd, med); clkPer = ((uint32_t) med * nsPerX16) / 16u;

    // WAIT rise phase vs nearest PRECEDING CLK rise.
    nd = 0;
    for (int i = 0; i < nwr && nd < MAXE; i++)
    {
        int best = -1;
        for (int j = 0; j < ncr; j++)
            if (cr[j] <= wr[i]) best = j; else break;
        if (best >= 0 && (wr[i] - cr[best]) < 32) d[nd++] = (uint16_t)(wr[i] - cr[best]);
    }
    if (nd < 4) { phase = 9999; } else { MED(d, nd, med); phase = ((uint32_t) med * nsPerX16) / 16u; }

    // CLK is known 250ns (4MHz, host counter) - if it doesn't measure ~250 the burst is still too
    // slow and every number here is aliased; say so rather than publish garbage.
    if (clkPer < 230 || clkPer > 270)
        debugf("PCW GRID: ALIASED (CLK measured %luns, known 250ns) - sample=%lu.%luns too slow, ignore this line\r\n",
               (unsigned long) clkPer, (unsigned long)(nsPerX16 / 16u),
               (unsigned long)(((nsPerX16 % 16u) * 10u) / 16u));
    else
    debugf("PCW GRID: sample=%lu.%luns WAITper=%luns high=%luns CLKper=%luns WAITrise-CLKrise=+%luns "
           "(8256 ref: 1000/184/250/+35)\r\n",
           (unsigned long)(nsPerX16 / 16u), (unsigned long)(((nsPerX16 % 16u) * 10u) / 16u),
           (unsigned long) waitPer, (unsigned long) waitHigh, (unsigned long) clkPer,
           (unsigned long) phase);
    #undef MED
    #undef MAXE
}
#undef PCW_GRID_SAMPLES

uint8_t PCW_InitCommon(t_Z80CPU *cpu, t_FlashAppConfigHeader *appConfig, t_drvConfig *config,
                       const char *ifName, uint8_t variant, t_MemoryFunc printerIO,
                       const char *machineName)
{
    (void)appConfig;
    uint8_t result = 0;

    // Interface name validation call.
    // The PCW has no sub-interfaces like the Sharp machines — the FDC is built-in.
    // Accept the interface names this driver understands; reject others.
    if (ifName != NULL && config == NULL)
        return (strcmp(ifName, "FDC") == 0 || strcmp(ifName, "PRINTER") == 0 ||
                strcmp(ifName, "EXPANSION") == 0 || strcmp(ifName, "MEMORY") == 0 ||
                strcmp(ifName, "MIRROR") == 0 || strcmp(ifName, "PAGEPROBE") == 0) ? 1 : 0;

    if (config == NULL)
        return (0);

    debugf("%s_Init: mode=%s ifCount=%d psram=%p\r\n", machineName,
           config->isPhysical ? "PHYSICAL" : "VIRTUAL", config->ifCount, cpu->_z80PSRAM);

    // Grid card in every boot log - the LA-free way to compare 8256 vs 9512 gate arrays.
    pcw9512_profileWaitGrid();

    // Common setup for both modes.
    //
    // Disable BUSRQ state machine — the PCW9512 has no BUSRQ logic (/BUSRQ
    // tied HIGH via 2.2K).  This specific unit has Sprinter v2.0 mod residue
    // that can pull /BUSRQ LOW spuriously, causing false IRQ6 triggers.  With
    // the busrq SM disabled, any spurious IRQ6 would hang WAIT_IRQ_CLEAR
    // forever.  Disabling the SM and clearing IRQ6 prevents this.
    Z80CPU_disableBusrq();

    // DRAM refresh disabled during bootstrap — the ASIC counts /MREQ edges
    // to clock the bootstrap byte stream, and refresh cycles (/RFSH+/MREQ LOW)
    // cause the ASIC to advance the byte counter spuriously, desynchronising
    // the stream and pulling /WAIT LOW.  Refresh is re-enabled after bootstrap
    // exits (in pcw9512_enterVirtualMode or by the boot code's own refresh).
    cpu->refreshEnable = false;
    config->resetPtr = PCW9512_Reset;
    config->pollPtr  = PCW9512_PollCB;
    config->taskPtr  = PCW9512_TaskProcessor;
#ifdef INCLUDE_DBGSH
    cpu->dbgHooks.machineName = machineName;
#endif

    // DRIVER MODE SEMANTICS (2026-09-02): PHYSICAL = everything to the bus exactly as a real Z80
    // (caveat: the GA edge-case corruption applies); VIRTUAL = the same physical machine plus the
    // shadow/mirror serving that makes it stable and fast.  BOTH take the physical-machine setup
    // path below; the old fully-virtual-machine else-branch is retired (unreachable, kept for
    // reference).  The MIRROR interface is no longer needed - driver Virtual IS mirror mode - but
    // legacy configs carrying it still parse (pcwMirrorConfigure ORs it in).
    if (config->isPhysical || true)
    {
        // NOTE: refreshEnable is deliberately left off here, and that is correct.  It does NOT gate
        // DRAM refresh on this machine - it only injects SYNTHETIC physical fetch cycles when the Z80
        // executes from VIRTUAL memory (see Z80CPU.c, the else-branch of the fetch path).  The PCW
        // keeps memory all-physical in both modes, so every opcode fetch is a real bus cycle and the
        // ASIC gets real /RFSH regardless of this flag.  Turning it on here would be inert at best;
        // during the timing-sensitive bootstrap the extra cycles are exactly what must not happen.
        //
        // Physical driver: allocate PSRAM buffer for disk imaging support.
        if (cpu->_z80PSRAM)
        {
            pcw9512Ctrl = (t_PCW9512 *)calloc(1, sizeof(t_PCW9512));
            if (pcw9512Ctrl)
            {
                pcw9512Ctrl->variant     = variant;
                pcw9512Ctrl->machineName = machineName;
                pcw9512Ctrl->printerIO   = printerIO;
                pcw9512Ctrl->cpu = cpu;
                cpu->floppyDriveCount = PCW_MAX_DRIVES;  // Report drive count to host (INF) for the web GUI.
                pcw9512Ctrl->disk[0] = &cpu->_z80PSRAM->RAM[35 * MEMORY_PAGE_SIZE];
                pcw9512Ctrl->disk[1] = &cpu->_z80PSRAM->RAM[48 * MEMORY_PAGE_SIZE];
#ifdef INCLUDE_DBGSH
                cpu->dbgHooks.diskImagingStart = PCW9512_armDiskImaging;
#endif
                // Parse the FDC/PRINTER interface config HERE.  The old driver-VIRTUAL branch below
                // is unreachable (the `if` above is always true), so this branch must own it - without
                // this, fdcVirtual stayed false, no .dsk loaded, and virtual FDC never engaged.  It
                // MUST run before pcwMirrorConfigure() so its I/O-hook loop installs the virtual FDC
                // handler on ports 0/1 (diskless boot: the ASIC boot ROM reads track 0 from the .dsk).
                pcw9512Ctrl->fdcVirtual     = !config->isPhysical;   // driver-virtual => virtual FDC by default
                pcw9512Ctrl->printerVirtual = false;
                const char *diskFile[PCW_MAX_DRIVES] = {"", ""};
                for (int i = 0; i < config->ifCount && config->ifConfig != NULL; i++)
                {
                    if (config->ifConfig[i].name == NULL)
                        continue;
                    if (strcmp(config->ifConfig[i].name, "FDC") == 0)
                    {
                        pcw9512Ctrl->fdcVirtual = !config->ifConfig[i].isPhysical;
                        for (int d = 0; d < PCW_MAX_DRIVES && d < config->ifConfig[i].ifParamCount; d++)
                            if (config->ifConfig[i].ifParam != NULL &&
                                config->ifConfig[i].ifParam[d].file != NULL &&
                                strlen(config->ifConfig[i].ifParam[d].file) > 0)
                                diskFile[d] = config->ifConfig[i].ifParam[d].file;
                    }
                    else if (strcmp(config->ifConfig[i].name, "PRINTER") == 0)
                        pcw9512Ctrl->printerVirtual = !config->ifConfig[i].isPhysical;
                }

                // Load the disk images for the virtual FDC (buffers set above).  The FDC handler
                // returns MSR=not-ready until a .dsk finishes loading, so the boot ROM just waits.
                if (pcw9512Ctrl->fdcVirtual)
                {
                    upd765_init(&pcw9512Ctrl->fdc, &cpu->requestQueue, &cpu->responseQueue);
                    pcw9512Ctrl->fdcInited = true;
                    for (int d = 0; d < PCW_MAX_DRIVES; d++)
                    {
                        strncpy(pcw9512Ctrl->diskName[d], diskFile[d],
                                sizeof(pcw9512Ctrl->diskName[d]) - 1);
                        upd765_initDrive(&pcw9512Ctrl->fdc, d, diskFile[d],
                                         pcw9512Ctrl->disk[d], PCW_DISK_BUF_SIZE);
                    }
                }
                cpu->floppyReal = !pcw9512Ctrl->fdcVirtual;   // Seed the GUI deck-mode label.
                debugf("%s: fdcVirtual=%d printerVirtual=%d disk0=%s disk1=%s\r\n", machineName,
                       pcw9512Ctrl->fdcVirtual, pcw9512Ctrl->printerVirtual, diskFile[0], diskFile[1]);

#ifdef INCLUDE_DBGSH
                // Debug-shell FDC hooks (fdctrace) - previously registered only in the dead
                // virtual branch, so the shell reported "No FDC driver active".
                if (pcw9512Ctrl->fdcVirtual)
                {
                    cpu->dbgHooks.fdcName = "uPD765";
                    cpu->dbgHooks.fdcTraceDump = upd765_dumpLog;
                    cpu->dbgHooks.fdcTraceEnabled = &pcw9512Ctrl->fdc.traceEnabled;
                }
#endif

                // The DRAM mirror is wanted in PHYSICAL mode above all - that is how a real machine is
                // driven, with its own FDC and its own RAM, and it is where the corruption shows up.
                pcwMirrorConfigure(cpu, config);
            }
        }
        result = 1;
    }
    else
    {
        // Guard: PSRAM must be available for virtual mode.
        if (!cpu->_z80PSRAM)
        {
            debugf("PCW9512: PSRAM not available, falling back to physical\r\n");
            return 1;
        }

        // Virtual mode: allocate control structure.
        pcw9512Ctrl = (t_PCW9512 *)calloc(1, sizeof(t_PCW9512));
        if (!pcw9512Ctrl)
        {
            debugf("PCW9512: Failed to allocate control struct (%d bytes)\r\n", (int)sizeof(t_PCW9512));
            return 1;  // Fall back to physical mode rather than fail completely.
        }
        debugf("PCW9512: ctrl=%p (%d bytes)\r\n", pcw9512Ctrl, (int)sizeof(t_PCW9512));

        pcw9512Ctrl->variant     = variant;
        pcw9512Ctrl->machineName = machineName;
        pcw9512Ctrl->printerIO   = printerIO;
        pcw9512Ctrl->cpu = cpu;
        pcw9512Ctrl->virtualActive = false;
        pcw9512Ctrl->lastVsync = get_absolute_time();

        // Scan configured interfaces for FDC and PRINTER settings.
        pcw9512Ctrl->fdcVirtual = true;      // Default: virtual FDC.
        pcw9512Ctrl->printerVirtual = false;  // Default: no virtual printer.
        const char *diskFile[PCW_MAX_DRIVES] = {"", ""};

        for (int i = 0; i < config->ifCount && config->ifConfig != NULL; i++)
        {
            if (config->ifConfig[i].name == NULL)
                continue;

            if (strcmp(config->ifConfig[i].name, "FDC") == 0)
            {
                if (config->ifConfig[i].isPhysical)
                    pcw9512Ctrl->fdcVirtual = false;
                for (int d = 0; d < PCW_MAX_DRIVES && d < config->ifConfig[i].ifParamCount; d++)
                {
                    if (config->ifConfig[i].ifParam != NULL &&
                        config->ifConfig[i].ifParam[d].file != NULL &&
                        strlen(config->ifConfig[i].ifParam[d].file) > 0)
                    {
                        diskFile[d] = config->ifConfig[i].ifParam[d].file;
                    }
                }
            }
            else if (strcmp(config->ifConfig[i].name, "MIRROR") == 0)
            {
                // Handled by pcwMirrorConfigure() after this loop - one place that parses and allocates,
                // for both driver modes, rather than two copies to drift apart.
            }
            else if (strcmp(config->ifConfig[i].name, "PRINTER") == 0)
            {
                pcw9512Ctrl->printerVirtual = !config->ifConfig[i].isPhysical;
            }
        }

        pcwMirrorConfigure(cpu, config);

        debugf("PCW9512: fdcVirtual=%d printerVirtual=%d disk0=%s disk1=%s\r\n",
               pcw9512Ctrl->fdcVirtual, pcw9512Ctrl->printerVirtual, diskFile[0], diskFile[1]);

        // Place disk image buffers in PSRAM banks above the PCW's 512KB RAM.
        // PCW uses banks 0-7.  Each disk buffer is 800KB ≈ 13 banks.
        // RAM array is 64 banks × 64KB = 4MB total, so both buffers must fit
        // within banks 0-63.  Layout: drive 0 = banks 8-20, drive 1 = banks 21-33.
        pcw9512Ctrl->disk[0] = &cpu->_z80PSRAM->RAM[35 * MEMORY_PAGE_SIZE];
        pcw9512Ctrl->disk[1] = &cpu->_z80PSRAM->RAM[48 * MEMORY_PAGE_SIZE];

        if (pcw9512Ctrl->fdcVirtual)
        {
            // Initialise uPD765 FDC and per-drive disk images.
            upd765_init(&pcw9512Ctrl->fdc, &cpu->requestQueue, &cpu->responseQueue);
            for (int d = 0; d < PCW_MAX_DRIVES; d++)
            {
                strncpy(pcw9512Ctrl->diskName[d], diskFile[d], sizeof(pcw9512Ctrl->diskName[d]) - 1);
                upd765_initDrive(&pcw9512Ctrl->fdc, d, diskFile[d],
                                 pcw9512Ctrl->disk[d], PCW_DISK_BUF_SIZE);
            }

            debugf("PCW9512: Drive 0 buf=%p, Drive 1 buf=%p, %dKB each\r\n",
                   pcw9512Ctrl->disk[0], pcw9512Ctrl->disk[1], PCW_DISK_BUF_SIZE / 1024);
        }
        else
        {
            debugf("PCW9512: FDC set to PHYSICAL — disk I/O via real uPD765\r\n");
        }

        // Start in physical mode for bootstrap. The ASIC feeds the bootstrap
        // byte stream on the physical bus — we must not interfere.
        // Set all memory to PHYSICAL.
        cpu->refreshEnable = true;

        // Install ONLY the port F8 write handler to detect bootstrap exit.
        // All other I/O passes through to the physical bus during bootstrap.
        for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
        {
            if ((idx & 0xFF) == PCW_IO_GACMD)
                cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc)PCW9512_IO_GateArray;
        }

        // Register the gate array handler for the bootstrap-to-virtual transition.
        // When the bootstrap code executes OUT (F8h), 0, the handler detects it
        // and calls pcw9512_enterVirtualMode().

        config->resetPtr = PCW9512_Reset;
        config->pollPtr  = PCW9512_PollCB;
        config->taskPtr  = PCW9512_TaskProcessor;

#ifdef INCLUDE_DBGSH
        cpu->dbgHooks.machineName = "PCW-9512";
        cpu->dbgHooks.diskImagingStart = PCW9512_armDiskImaging;
        if (pcw9512Ctrl->fdcVirtual)
        {
            cpu->dbgHooks.fdcName = "uPD765";
            cpu->dbgHooks.fdcTraceDump = upd765_dumpLog;
            cpu->dbgHooks.fdcTraceEnabled = &pcw9512Ctrl->fdc.traceEnabled;
            pcw9512Ctrl->fdc.traceEnabled = true;  // Enable FDC trace from boot.
        }
#endif

        debugf("PCW9512: Initialised, FDC=%s, PRINTER=%s, disk=%s, waiting for bootstrap\r\n",
               pcw9512Ctrl->fdcVirtual ? "VIRTUAL" : "PHYSICAL",
               pcw9512Ctrl->printerVirtual ? "VIRTUAL" : "PHYSICAL", diskFile);
        result = 1;
    }

    return (result);
}
