// SPDX-License-Identifier: BSD-3-Clause
// gg.h -- the Galaga board (Namco, 1981) as MAME 0.288's galaga.cpp runs
// it: three Z80s on one map, the 06XX bus controller, the 51XX (inputs)
// and 54XX (noise) custom chips as MB88 MCUs, the two 74LS259 latches,
// the watchdog and the screen's timing, all on lib/sched so the CPUs
// interleave as MAME's do. The picture's state is kept at each VBLANK for
// ggvid.c, and the sound chips' writes go to ggsnd.c with their times.
//
// The board's logic follows MAME's galaga.cpp, namco06.cpp, namco51.cpp,
// namco54.cpp and starfield_05xx.cpp (BSD-3-Clause, by Nicola Salmoria,
// Mike Harris, Aaron Giles and Robert Hildinger); see THIRD-PARTY.md.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define GG_MAIN_HZ 3072000u             // MASTER_CLOCK / 6: each Z80

// the ROMs, as the board reads them (gg_roms_ready() checks they're there)
typedef struct {
    uint8_t main[0x4000], sub[0x1000], sub2[0x1000];
    uint8_t gfx1[0x1000];               // characters (init_galaga's swap done by gg_init)
    uint8_t gfx2[0x2000];               // sprites
    uint8_t proms[0x220];               // palette, character and sprite lookup
    uint8_t snd[0x100];                 // the WSG's waveforms (prom-1.1d)
    uint8_t mcu51[0x400], mcu54[0x400];
} gg_roms_t;
extern gg_roms_t gg_rom;

// what a picture is made from, as it is at a VBLANK's start (MAME draws
// the frame there, before the VBLANK's callbacks)
typedef struct {
    uint8_t vram[0x800];                // tiles 0x000-0x3ff, colours 0x400-0x7ff
    uint8_t spr[3][0x80];               // ram1, ram2 and ram3 from 0x380: the sprites
    uint16_t star_p0;                   // the starfield's LFSR, as a place in its sequence, at the first visible pixel
    uint8_t star_on, star_a, star_b;    // enabled, and its two sets
    uint8_t flip;
} gg_pic_t;

// the starfield's LFSR lap: its hits in order (the 05XX draws a star at a
// hit whose set is on), with the colour (0-63, the star palette's index)
typedef struct {
    uint16_t at;                        // the hit's place in the lap (0: the seed, 0x7fff)
    uint8_t set, colour;
} gg_star_t;
#define GG_STARS_MAX 256
extern gg_star_t gg_stars[GG_STARS_MAX];
extern int gg_nstars;

// the inputs, active low as the board reads them (MAME's IN0, IN1, DSWA, DSWB)
extern uint8_t gg_in0, gg_in1, gg_dswa, gg_dswb;

// ---- the board -------------------------------------------------------------------------
// power on and the machine's reset (gg_rom loaded first)
void gg_init(void);
// run the board until its main CPU's clock reaches `cycles` from power on
void gg_run_to(uint64_t cycles);
// one frame: to the next VBLANK start, where MAME's frame_done runs
void gg_run_frame(void);
// the board's time in main CPU cycles from power on: where the last run
// stopped (gg_time), and the moment now, in a callback too (gg_now)
uint64_t gg_time(void);
uint64_t gg_now(void);
// frames: VBLANK starts so far
extern uint32_t gg_frames;
// at each VBLANK start, after the picture's state is taken (the board's hook)
extern void (*gg_vblank_hook)(const gg_pic_t *pic);

// what the board counts, for the note and the tests
typedef struct {
    uint32_t watchdog;                  // times the watchdog would have reset the board (should stay 0)
    uint32_t flip_frames;               // frames drawn flipped (cocktail), which the cart draws upright
    uint32_t serial;                    // the MCUs' serial port turned on or off (the 51XX: once)
    uint32_t serial_bad;                // to a mode MAME stops at (never)
} gg_stats_t;
extern gg_stats_t gg_stats;

// ---- for the Mac's tests ---------------------------------------------------------------
uint8_t *gg_ram(int which);             // 0 video RAM (0x800), 1-3 RAM 1-3 (0x400 each)
typedef struct { uint16_t pc, sp, af, bc, de, hl, ix, iy; } gg_z80r_t;
void gg_z80_regs(int cpu, gg_z80r_t *r);
typedef struct { uint8_t pc, pa, a, x, y, pio, th, tl; } gg_mcur_t;
void gg_mcu_regs(int which, gg_mcur_t *r);   // 0 the 51XX, 1 the 54XX
// a write the Mac's test logs as MAME's tap would (name, address, data,
// whole seconds and attoseconds of machine time)
extern void (*gg_tap_hook)(const char *name, unsigned addr, unsigned data, uint32_t sec, int64_t attos);
// a Z80 instruction about to run (Mac traces): cpu, its cycles since reset
extern void (*gg_trace_hook)(int cpu);
uint64_t gg_cpu_total(int d);           // d: 0-2 the Z80s, 3 the 51XX, 4 the 54XX
