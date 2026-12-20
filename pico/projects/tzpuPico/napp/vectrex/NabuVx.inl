// NabuVx.inl: vx.h, vx.c and m6809.h of the Parrot Cart's Vectrex plugin 0.1.8 in one file. Its names were changed so
// that it can be compiled with the other drivers, its functions are in RAM, and it tells which AY registers were written.
//
// License:         BSD 3-Clause, see LICENSE.parrot-vectrex
//
// vx.c -- see vx.h.
//
// Time is kept in quarters of a CPU cycle (vt_t): MAME delays the analog
// signals by 8,500 ns, 12.75 cycles, and everything else is whole cycles.
// It is 32 bits, counted from a base that is moved up every 20 seconds or
// so (rebase()): 64-bit times cost the M33 a third of this file's time.
// Nothing is stepped: the VIA's timers and the delayed analog changes are
// events with a time, run in time order (and, at the same time, in the order
// they were set: MAME's scheduler does the same) whenever the CPU touches
// the VIA and at the end of each run. Between two events the beam moves in
// a straight line.
#include <stddef.h>
// vx.h -- the Vectrex (GCE, 1982): a 6809 at 1.5 MHz, a 6522 VIA, the DAC
// with its sample-and-holds and the two integrators that move the beam, an
// AY-3-8912, 1K of RAM, the 8K system ROM and a cartridge. Portable C: the
// plugin and the Mac tests share it.
//
// The 6809 is the Star Wars plugin's (../starwars/m6809_core.h), with every
// bus cycle counted so a VIA access knows its cycle. The VIA, the analog
// side and the cartridge are ports of MAME 0.288's (BSD-3-Clause):
// src/mame/miltonbradley/vectrex.cpp, vectrex_m.cpp, vectrex_v.cpp (Mathis
// Rosenhauer; thanks there to Christopher Salomon and Bruce Tomlin),
// src/devices/machine/6522via.cpp (Peter Trauner, Mathis Rosenhauer),
// src/devices/bus/vectrex (Fabio Priuli).
//
// No ROM is in here: the system ROM and the cartridge are the user's own,
// put in their places (vx_rom(), vx_cart()) before vx_init().

#define VX_ROM_SIZE   0x2000        // the system ROM, $E000-$FFFF
#define VX_CART_MAX   0x10000       // a cartridge: 32K at $0000, or two banks of it chosen by PB6
#define VX_CPU_HZ     1500000       // 6 MHz / 4
// a TV frame (the console's 59.9227 a second) of the Vectrex's clock, << 8
#define VX_FRAME_CYCLES_Q8 ((uint32_t)((uint64_t)VX_CPU_HZ * 256 * 10000 / 599227))

static uint8_t *vx_rom(void);              // where the system ROM's 8K goes
static uint8_t *vx_cart(void);             // where a cartridge's bytes go (VX_CART_MAX)
// the pictures' room, free until vx_init(): the plugin's messages are drawn there
#define VX_SCRATCH    50000
static uint8_t *vx_scratch(void);
// once those are in place; cart_size 0: no cartridge (the ROM's own game).
// seed: two bytes for the RAM the ROM's game takes its random numbers from
// (MAME does the same: Mine Storm's mines aren't scattered with a seed of 0)
static void vx_init(uint32_t cart_size, uint16_t seed);
static void vx_reset(void);

// the two controllers: the sticks -128..127 (x right, y up), and the eight
// buttons, 1 = pressed: bits 0-3 player 1's buttons 1-4, bits 4-7 player 2's
typedef struct {
    int8_t x[2], y[2];
    uint8_t buttons;
} vx_inputs_t;
static void vx_inputs(const vx_inputs_t *in);

static void vx_run(uint32_t cycles);       // cycles of the 1.5 MHz clock

// A vector as the beam drew it, in 1/64 of MAME's screen units from the
// screen's middle, x right and y up. The integrators move 550/65536 of a
// unit a cycle for each step of the DAC, so the ROM's full-size square
// (127 at scale $7F) reaches +-135 units; the screen shows about +-140
// across and +-175 up and down. A dot is a vector of no length.
typedef struct {
    int16_t x0, y0, x1, y1;
    uint8_t z;                      // brightness, 1-254 (twice the Z level)
    uint8_t text;                   // 1: part of raster text, which vx_text() has as characters
} vx_vec_t;
#define VX_VEC_MAX 4000         // (the most seen in 236 games and demos: 3,395)
#define VX_UNIT    64

// Raster text. The system ROM writes text as a television would: seven
// sweeps a line, the beam switched by the VIA's shift register, eight bits
// a character. On the tube a dot is a fraction of a millimetre; on a
// picture 160 pixels wide two dots fall in one pixel and nothing can be
// read. So each byte shifted out in such a sweep is also kept as what it
// is, a row of a character, for the picture's maker to draw a dot a pixel
// (vxcv.c). Three or more sweeps under one another are text; fewer (a
// dashed line) stay vectors only.
typedef struct {
    int16_t x, y;                   // where its first bit starts, in 1/64 units
    int16_t pitch;                  // a bit's width, in 1/1024 units
    uint16_t block;                 // the lines of one piece of text share this
    uint8_t row, col;               // the sweep within it (0 the first), the character along it
    uint8_t bits;                   // the byte: bit 7 first
    uint8_t z;
} vx_text_t;
#define VX_TEXT_MAX 1400

// The picture: a count that goes up when a refresh is complete (the game
// started the VIA's timer 2 again), and that refresh's vectors, valid until
// the next vx_run().
static uint32_t vx_picture(const vx_vec_t **v, int *n);
static void vx_text(const vx_text_t **t, int *n);      // that picture's raster text

// the AY-3-8912 as it is now: its registers, and its envelope's level (0-15)
typedef struct {
    uint8_t reg[16];
    uint8_t env;
} vx_ay_t;
static void vx_ay(vx_ay_t *ay);

// The DAC's sound channel (samples, speech): the levels since the last
// call, VX_SAMPLE_DIV cycles apart, with the resting level taken off,
// -32768..32767 (at most max; the newest are kept). *playing: the level
// moved often enough that something is being played.
#define VX_SAMPLE_DIV 180           // 8,333 a second: about 139 a TV frame
#define VX_SAMPLE_MAX 512
static int vx_samples(int16_t *out, int max, bool *playing);

// counts
typedef struct {
    uint64_t cycles;
    uint16_t pc;
    uint32_t via_reads, via_writes, events, irqs, t2_starts, points, dropped, dac_writes, bank_switches;
} vx_stats_t;
static void vx_stats(vx_stats_t *s);
static uint8_t vx_peek(uint16_t a);        // RAM, ROM and cartridge (not the VIA)
// m6809.h -- a Motorola 6809 for the Star Wars plugin. The core itself is
// m6809_core.h, a template: each CPU (the game's and the sound board's)
// includes it once with its own memory macros, so the bus decode is inlined
// into the instruction loop.
//
// Written for this plugin; MAME's m6809 (BSD-3-Clause, src/devices/cpu/m6809)
// was the reference for the flags, the cycle counts and the interrupt
// entry, and the test (test/trace.sh) compares it with MAME's, instruction
// by instruction.
#include <stdint.h>

enum { CC_C = 1, CC_V = 2, CC_Z = 4, CC_N = 8, CC_I = 0x10, CC_H = 0x20, CC_F = 0x40, CC_E = 0x80 };

typedef struct {
    uint16_t pc, x, y, u, s;
    uint8_t a, b, dp, cc;
    union {
        struct {
            uint8_t irq, firq, nmi; // the lines (nmi: an edge waiting)
            uint8_t wait;           // 1: SYNC, 2: CWAI (the state is stacked)
        };
        uint32_t pending;           // any of them
    };
    uint8_t wofs;                   // the last STA / STB's write: cycles into its instruction
    int32_t icount;                 // cycles left in this run
    uint64_t end;                   // the cycle count this run ends at
} m6809_t;

// cycles run since reset, to the start of the instruction now running
static inline uint64_t m6809_now(const m6809_t *c) { return c->end - (uint64_t)(int64_t)c->icount; }
// end the run after this instruction (a handler's: the other CPU's turn)
static inline void m6809_stop(m6809_t *c) {
    if (c->icount > 0) {
        c->end -= (uint64_t)c->icount;
        c->icount = 0;
    }
}

// N and Z for a byte (the core's loads, stores and logic)

#define VX_HOT __attribute__((section(".time_critical.vx")))

typedef int32_t vt_t;
#define VT_NEVER      INT32_MAX
#define CYC(n)        ((vt_t)(n) * 4)
#define ANALOG_DELAY  51            // 8,500 ns
#define INT_PER_CLOCK 550
#define IFR_DELAY     3

// a refresh: no shorter than this (a second start of timer 2 inside one
// doesn't cut the picture in two), and cut at this if the game never
// starts timer 2
#define REFRESH_MIN   12000
#define REFRESH_MAX   45000

enum { A_X, A_ZR, A_Z, A_AUDIO, A_Y };      // MAME's names: A_X is the multiplexer's channel 0, which is
                                            // the beam's up and down; A_Y is the DAC itself, left and right
enum { INT_CA2 = 1, INT_CA1 = 2, INT_SR = 4, INT_CB2 = 8, INT_CB1 = 0x10, INT_T2 = 0x20, INT_T1 = 0x40, INT_ANY = 0x80 };
enum { TM_T1, TM_T2, TM_SHIFT, TM_SHIFT_IRQ, TM_CA2, TM_N };
enum { EV_ANALOG, EV_RAMP, EV_ZERO };

#define FIFO_N 64                   // delayed analog changes waiting (51 quarters: a dozen at most)

static struct {
    uint8_t rom[VX_ROM_SIZE];
    uint8_t cart[VX_CART_MAX];
    uint8_t ram[0x400];
    uint32_t cart_at;               // the 32K at $0000 now
    uint32_t cart_size;
    bool cart_banked, cart_sram;
    uint64_t base;                  // the cycle that time 0 is

    // the VIA (MAME's via6522_device, the parts a Vectrex uses)
    uint8_t out_a, out_b, ddr_a, ddr_b, t1ll, t1lh, t2ll, t2lh, sr, acr, pcr, ier, ifr;
    uint8_t t1_active, t1_pb7, t2_active, shift_counter, out_ca2, out_cb1, out_cb2;
    vt_t time1, time2;
    struct { vt_t at; uint32_t seq; bool on; } tm[TM_N];
    uint32_t seq;
    vt_t cur;                       // the time of what is being done now
    vt_t next;                      // nothing is due before this

    // the analog side (MAME's vectrex_base_state)
    uint8_t via_out[2];             // PORTB, PORTA as the board sees them
    int8_t analog[5];
    uint8_t blank, ramp, cb2;
    uint8_t ramp_sched;             // RAMP as the last change set for it will leave it
    int32_t x_int, y_int;           // MAME's: 16.16 screen units, x the long way (up)
    vt_t vector_start;
    struct { vt_t at; uint32_t seq; uint32_t param; uint8_t kind; } fifo[FIFO_N];
    uint8_t fifo_r, fifo_w;
    uint32_t zero_seq;              // the zeroing now waiting (an earlier one is dropped)

    // the picture
    vx_vec_t vec[2][VX_VEC_MAX];
    int nvec[2];
    uint8_t draw;                   // the buffer being drawn into
    uint32_t pictures;
    int32_t last_x, last_y;         // the last point, as a vector's end
    bool have_dot;
    vt_t refresh_at;                // when this refresh started
    // raster text (vx.h)
    vx_text_t text[2][VX_TEXT_MAX];
    int ntext[2];
    bool txt_tag;                   // a sweep of text is being drawn: its vectors are marked
    uint8_t txt_row, txt_col;
    uint16_t txt_block;
    int16_t txt_x0, txt_y0;         // where this sweep started
    vt_t txt_last;                  // its last byte's time
    int txt_first_vec, txt_first_text;      // the block's first vector and character

    // the AY-3-8912
    uint8_t ay[16], ay_latch;
    uint16_t ay_new;                // registers written
    bool ay_active;
    vt_t env_at;                    // when the envelope's shape was last written

    // the controllers
    uint8_t pot[4];                 // x1 y1 x2 y2, 0-255
    uint8_t buttons;                // as the AY's port reads them: 0 = pressed

    // the DAC's sound channel
    uint8_t dac_level;
    int32_t dac_rest;               // the resting level, << 8
    vt_t dac_next;
    int16_t samples[VX_SAMPLE_MAX];
    uint16_t nsamples;
    uint16_t dac_moves;
    uint8_t dac_playing;

    vx_stats_t stats;
} vxm;

static m6809_t vxcpu;
static uint32_t vxsub;                // bus cycles into the instruction now running

#define NZ1(i)  ((i) & 0x80 ? CC_N : (i) == 0 ? CC_Z : 0)
#define NZ4(i)  NZ1(i), NZ1((i) + 1), NZ1((i) + 2), NZ1((i) + 3)
#define NZ16(i) NZ4(i), NZ4((i) + 4), NZ4((i) + 8), NZ4((i) + 12)
#define NZ64(i) NZ16(i), NZ16((i) + 16), NZ16((i) + 32), NZ16((i) + 48)
static uint8_t m6809_nz[256] = {NZ64(0), NZ64(64), NZ64(128), NZ64(192)};

static uint8_t *vx_rom(void) { return vxm.rom; }
static uint8_t *vx_cart(void) { return vxm.cart; }
static uint8_t *vx_scratch(void) { return (uint8_t *)vxm.vec; }
_Static_assert(sizeof vxm.vec >= VX_SCRATCH, "the scratch room is there");

// ---- the picture -------------------------------------------------------------------
// MAME's vectrex_base_state::add_point, made into vectors as its screen_update
// hands them to the vector device: a line from the last point to this one,
// if this one's intensity isn't 0.
static inline int16_t unit(int32_t v) {     // 16.16 screen units to 1/64s, kept in an int16_t
    v >>= 10;
    return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

static void VX_HOT add_point(int32_t x, int32_t y, int intensity) {
    bool moved = x != vxm.last_x || y != vxm.last_y;
    vxm.stats.points++;
    if (intensity > 0) {
        int n = vxm.nvec[vxm.draw];
        vx_vec_t *v = &vxm.vec[vxm.draw][n];
        uint8_t z = (uint8_t)(intensity > 254 ? 254 : intensity);
        if (!moved && vxm.have_dot) {         // the beam still where it was: the same dot (its brightest)
            if (v[-1].z < z) v[-1].z = z;
        } else if (n < VX_VEC_MAX) {
            // (MAME's x is the screen's long side: up)
            v->x0 = unit(vxm.last_y - (150 << 16));
            v->y0 = unit(vxm.last_x - (200 << 16));
            v->x1 = unit(y - (150 << 16));
            v->y1 = unit(x - (200 << 16));
            v->z = z;
            v->text = vxm.txt_tag && vxm.cur - vxm.txt_last <= CYC(20);
            vxm.nvec[vxm.draw] = n + 1;
            vxm.have_dot = !moved;
        } else {
            vxm.stats.dropped++;
        }
    } else {
        vxm.have_dot = false;
    }
    vxm.last_x = x;
    vxm.last_y = y;
}

// the block of text so far is over: fewer than three sweeps weren't text
static void text_block_end(void) {
    if (vxm.txt_row < 2) {             // (0xFF: none open)
        for (int i = vxm.txt_first_vec; i < vxm.nvec[vxm.draw]; i++) vxm.vec[vxm.draw][i].text = 0;
        vxm.ntext[vxm.draw] = vxm.txt_first_text;
    }
    vxm.txt_tag = false;
    vxm.txt_row = 0xFF;
    vxm.txt_first_vec = vxm.nvec[vxm.draw];
    vxm.txt_first_text = vxm.ntext[vxm.draw];
}

static void VX_HOT end_refresh(void) {
    text_block_end();
    vxm.draw ^= 1;
    vxm.nvec[vxm.draw] = 0;
    vxm.ntext[vxm.draw] = 0;
    vxm.txt_first_vec = vxm.txt_first_text = 0;
    vxm.have_dot = false;
    vxm.pictures++;
    vxm.refresh_at = vxm.cur;
}

static void vx_text(const vx_text_t **t, int *n) {
    *t = vxm.text[vxm.draw ^ 1];
    *n = vxm.ntext[vxm.draw ^ 1];
}

static uint32_t vx_picture(const vx_vec_t **v, int *n) {
    *v = vxm.vec[vxm.draw ^ 1];
    *n = vxm.nvec[vxm.draw ^ 1];
    return vxm.pictures;
}

// ---- the analog side ---------------------------------------------------------------
static inline int32_t clamp_int(int64_t v) {    // (an integrator stops at its rail; MAME's just overflows)
    const int64_t lim = (int64_t)500 << 16;
    return (int32_t)(v > lim + (200 << 16) ? lim + (200 << 16) : v < -lim ? -lim : v);
}

// quarters of a cycle since the beam's last point (an integrator is at its rail long before this limit)
static inline int32_t beam_time(void) {
    int32_t dt = vxm.cur - vxm.vector_start;
    return dt > 2000000 ? 2000000 : dt;
}

static void VX_HOT update_vector(void) {
    if (!vxm.ramp) {
        int64_t length = INT_PER_CLOCK * beam_time() / 4;
        vxm.x_int = clamp_int(vxm.x_int + length * (vxm.analog[A_X] + vxm.analog[A_ZR]));
        vxm.y_int = clamp_int(vxm.y_int + length * (vxm.analog[A_Y] + vxm.analog[A_ZR]));
        add_point(vxm.x_int, vxm.y_int, 2 * vxm.analog[A_Z] * vxm.blank);
    } else if (vxm.blank) {
        add_point(vxm.x_int, vxm.y_int, 2 * vxm.analog[A_Z]);
    }
    vxm.vector_start = vxm.cur;
}

// A byte's first bit is leaving the shift register. If the beam is sweeping
// level, left to right, it is a character's row: next along this sweep, or
// the start of the next sweep down, or of another piece of text.
static void VX_HOT text_byte(void) {
    int h = vxm.analog[A_Y] + vxm.analog[A_ZR];
    if (vxm.ramp || h <= 0 || vxm.analog[A_X] + vxm.analog[A_ZR] != 0 || vxm.analog[A_Z] <= 0) return;
    int64_t length = INT_PER_CLOCK * beam_time() / 4;
    int16_t x = unit(clamp_int(vxm.y_int + length * h) - (150 << 16)), y = unit(vxm.x_int - (200 << 16));
    if (vxm.txt_tag && vxm.cur - vxm.txt_last <= CYC(30)) {
        vxm.txt_col++;
    } else {
        int dx = x - vxm.txt_x0, dy = vxm.txt_y0 - y;
        if (vxm.txt_row < 15 && vxm.cur - vxm.txt_last < CYC(4000) && dx > -2 * VX_UNIT && dx < 2 * VX_UNIT && dy > 0 && dy < 8 * VX_UNIT) {
            vxm.txt_row++;
        } else {
            text_block_end();
            vxm.txt_block++;
            if (!vxm.txt_block) vxm.txt_block = 1;
            vxm.txt_row = 0;
        }
        vxm.txt_col = 0;
        vxm.txt_x0 = x;
        vxm.txt_y0 = y;
        vxm.txt_tag = true;
    }
    vxm.txt_last = vxm.cur;
    int n = vxm.ntext[vxm.draw];
    if (n < VX_TEXT_MAX) {
        vx_text_t *t = &vxm.text[vxm.draw][n];
        t->x = x;
        t->y = y;
        t->pitch = (int16_t)((2 * INT_PER_CLOCK * h) >> 6);
        t->block = vxm.txt_block;
        t->row = vxm.txt_row;
        t->col = vxm.txt_col;
        t->bits = vxm.sr;
        t->z = (uint8_t)(2 * vxm.analog[A_Z]);
        vxm.ntext[vxm.draw] = n + 1;
    }
}

static inline void next_is(vt_t at) {
    if (at < vxm.next) vxm.next = at;
}

static void VX_HOT delayed(uint8_t kind, uint32_t param) {
    uint8_t w = vxm.fifo_w;
    vxm.fifo[w].at = vxm.cur + ANALOG_DELAY;
    vxm.fifo[w].seq = vxm.seq++;
    vxm.fifo[w].kind = kind;
    vxm.fifo[w].param = param;
    if (kind == EV_ZERO) vxm.zero_seq = vxm.fifo[w].seq;
    vxm.fifo_w = (uint8_t)((w + 1) % FIFO_N);
    if (vxm.fifo_w == vxm.fifo_r) vxm.fifo_r = (uint8_t)((vxm.fifo_r + 1) % FIFO_N);   // (never: it would take 64 writes in 13 cycles)
    next_is(vxm.fifo[w].at);
}

// the DAC's sound channel: the level held since the last write, a sample
// every VX_SAMPLE_DIV cycles
static void VX_HOT dac_to(vt_t t) {
    while (vxm.dac_next <= t) {
        int32_t s = ((int32_t)vxm.dac_level << 8) - vxm.dac_rest;
        vxm.dac_rest += s >> 8;                               // the resting level follows, slowly (30 ms)
        if (vxm.nsamples == VX_SAMPLE_MAX) {
            memmove(vxm.samples, vxm.samples + 1, sizeof vxm.samples - sizeof vxm.samples[0]);
            vxm.nsamples--;
        }
        vxm.samples[vxm.nsamples++] = (int16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
        vxm.dac_next += CYC(VX_SAMPLE_DIV);
    }
}

static void VX_HOT multiplexer(int mux) {
    delayed(EV_ANALOG, (uint32_t)(vxm.via_out[1] << 9 | 0x100 | mux));
    if (mux == A_AUDIO) {
        uint8_t level = vxm.via_out[1] ^ 0x80;                // (the NOT gate on the schematic)
        vxm.stats.dac_writes++;
        if (level != vxm.dac_level) {
            dac_to(vxm.cur);
            vxm.dac_level = level;
            if (vxm.dac_moves < 0xFFFF) vxm.dac_moves++;
        }
    }
}

static void VX_HOT ay_write(bool address, uint8_t data) {
    if (address) {
        vxm.ay_active = (data >> 4) == 0;
        if (vxm.ay_active) vxm.ay_latch = data & 15;
    } else if (vxm.ay_active) {
        vxm.ay[vxm.ay_latch] = data;
        vxm.ay_new |= 1u << vxm.ay_latch;
        if (vxm.ay_latch == 13) vxm.env_at = vxm.cur;
    }
}

static void VX_HOT via_pb_w(uint8_t data) {
    // cartridge bank switching
    if (vxm.cart_banked && ((data ^ vxm.via_out[0]) & 0x40)) {
        vxm.cart_at = ((data >> 6) & 1) * 0x8000u;
        vxm.stats.bank_switches++;
    }
    // sound
    if (data & 0x10) ay_write(data & 0x08, vxm.via_out[1]);
    if (!(data & 1) && (vxm.via_out[0] & 1)) multiplexer((data >> 1) & 3);
    vxm.via_out[0] = data;
    // (MAME sets RAMP again on every write; one that leaves it as it will be
    // anyway would only cut the vector being drawn in two)
    if ((data & 0x80) != vxm.ramp_sched) {
        vxm.ramp_sched = data & 0x80;
        delayed(EV_RAMP, data & 0x80);
    }
}

static void VX_HOT via_pa_w(uint8_t data) {
    // the DAC's output always goes to the Y integrator
    vxm.via_out[1] = data;
    delayed(EV_ANALOG, A_Y);
    if (!(vxm.via_out[0] & 1)) multiplexer((vxm.via_out[0] >> 1) & 3);
}

static void VX_HOT via_ca2_w(int state) {
    if (state == 0) delayed(EV_ZERO, 0);
}

static void VX_HOT via_cb2_w(int state) {
    if (vxm.cb2 != state) {
        update_vector();            // (MAME's update_blank, a timer of no delay)
        vxm.blank = (uint8_t)state;
        vxm.cb2 = (uint8_t)state;
    }
}

static uint8_t VX_HOT via_pb_r(void) {
    int pot = vxm.pot[(vxm.via_out[0] & 6) >> 1] - 0x80;
    if (pot > (int8_t)vxm.via_out[1]) vxm.via_out[0] |= 0x20;
    else vxm.via_out[0] &= (uint8_t)~0x20;
    return vxm.via_out[0];
}

static uint8_t VX_HOT via_pa_r(void) {
    // BDIR inactive, BC1 active: the PSG can be read
    if (!(vxm.via_out[0] & 0x10) && (vxm.via_out[0] & 0x08)) {
        uint8_t v = 0xFF;
        if (vxm.ay_active) {
            if (vxm.ay_latch == 14) vxm.ay[14] = vxm.buttons;
            v = vxm.ay[vxm.ay_latch];
        }
        vxm.via_out[1] = v;
    }
    return vxm.via_out[1];
}

static void VX_HOT fifo_fire(void) {
    uint8_t r = vxm.fifo_r;
    uint8_t kind = vxm.fifo[r].kind;
    uint32_t param = vxm.fifo[r].param;
    uint32_t seq = vxm.fifo[r].seq;
    vxm.fifo_r = (uint8_t)((r + 1) % FIFO_N);
    switch (kind) {
    case EV_ANALOG:
        update_vector();
        if (param & 0x100) vxm.analog[param & 0xFF] = (int8_t)(param >> 9);
        else vxm.analog[param] = (int8_t)vxm.via_out[1];
        break;
    case EV_RAMP:
        update_vector();
        vxm.ramp = (uint8_t)param;
        break;
    default:                        // EV_ZERO (MAME's timer is adjusted, so only the last one set runs)
        if (seq != vxm.zero_seq) break;
        vxm.x_int = (200 << 16) + vxm.analog[A_ZR] * INT_PER_CLOCK;
        vxm.y_int = (150 << 16) + vxm.analog[A_ZR] * INT_PER_CLOCK;
        add_point(vxm.x_int, vxm.y_int, 0);
        break;
    }
}

// ---- the VIA -------------------------------------------------------------------------
#define T1_VALUE (vxm.t1ll + (vxm.t1lh << 8))
#define T2_VALUE (vxm.t2ll + (vxm.t2lh << 8))
#define SR_MODE  (vxm.acr & 0x1C)
#define SR_DISABLED   (SR_MODE == 0x00)
#define SI_T2_CONTROL (SR_MODE == 0x04)
#define SI_O2_CONTROL (SR_MODE == 0x08)
#define SI_EXT_CONTROL (SR_MODE == 0x0C)
#define SO_T2_RATE    (SR_MODE == 0x10)
#define SO_T2_CONTROL (SR_MODE == 0x14)
#define SO_O2_CONTROL (SR_MODE == 0x18)
#define SO_EXT_CONTROL (SR_MODE == 0x1C)

static void VX_HOT arm(int k, vt_t at) {
    vxm.tm[k].at = at;
    vxm.tm[k].seq = vxm.seq++;
    vxm.tm[k].on = true;
    next_is(at);
}

static void VX_HOT output_irq(void) {
    if (vxm.ier & vxm.ifr & 0x7F) {
        if (!(vxm.ifr & INT_ANY)) {
            vxm.ifr |= INT_ANY;
            vxcpu.irq = 1;
            m6809_stop(&vxcpu);       // the run that follows sees the line
            vxm.stats.irqs++;
        }
    } else if (vxm.ifr & INT_ANY) {
        vxm.ifr &= (uint8_t)~INT_ANY;
        vxcpu.irq = 0;
    }
}

static void VX_HOT set_int(uint8_t bits) {
    if (!(vxm.ifr & bits)) {
        vxm.ifr |= bits;
        output_irq();
    }
}

static void VX_HOT clear_int(uint8_t bits) {
    if (vxm.ifr & bits) {
        vxm.ifr &= (uint8_t)~bits;
        output_irq();
    }
}

static void VX_HOT output_pa(void) { via_pa_w((uint8_t)((vxm.out_a & vxm.ddr_a) | ~vxm.ddr_a)); }

static void VX_HOT output_pb(void) {
    uint8_t pb = (uint8_t)((vxm.out_b & vxm.ddr_b) | ~vxm.ddr_b);
    if (vxm.acr & 0x80) pb = (uint8_t)((pb & 0x7F) | vxm.t1_pb7 << 7);
    via_pb_w(pb);
}

static uint8_t VX_HOT input_pa(void) { return (uint8_t)((~vxm.ddr_a & via_pa_r()) | (vxm.out_a & vxm.ddr_a)); }

static uint8_t VX_HOT input_pb(void) {
    uint8_t pb = (uint8_t)~vxm.ddr_b;
    if (vxm.ddr_b != 0xFF) pb &= via_pb_r();
    pb |= vxm.out_b & vxm.ddr_b;
    if (vxm.acr & 0x80) pb = (uint8_t)((pb & 0x7F) | vxm.t1_pb7 << 7);
    return pb;
}

static void VX_HOT shift_out(void) {
    if (vxm.shift_counter == 15 && SO_O2_CONTROL) text_byte();
    if (vxm.shift_counter & 1) {      // the top bit goes out on a falling edge
        vxm.out_cb2 = (vxm.sr >> 7) & 1;
        vxm.sr = (uint8_t)(vxm.sr << 1 | vxm.out_cb2);
        via_cb2_w(vxm.out_cb2);
        if (vxm.shift_counter == 1 && SO_EXT_CONTROL) set_int(INT_SR);
    } else if (!SO_T2_RATE) {
        if (vxm.shift_counter == 0 && (SO_O2_CONTROL || SO_T2_CONTROL)) set_int(INT_SR);
    }
    vxm.shift_counter = (vxm.shift_counter - 1) & 15;
}

static void VX_HOT shift_in(void) {
    if (!(vxm.shift_counter & 1)) {
        vxm.sr = (uint8_t)(vxm.sr << 1);            // (CB2 as an input reads 0)
        if (vxm.shift_counter == 0 && !SR_DISABLED) arm(TM_SHIFT_IRQ, vxm.cur + CYC(1));
    }
    vxm.shift_counter = (vxm.shift_counter - 1) & 15;
}

static void VX_HOT shift_start(int edges) {            // after a read or a write of the shift register
    if (!(SI_EXT_CONTROL || SO_EXT_CONTROL)) {
        vxm.out_cb1 = 1;
        vxm.shift_counter = 15;
    } else {
        vxm.shift_counter = 16;                   // (CB1 as an input reads 0; nothing clocks it)
    }
    clear_int(INT_SR);
    if (SO_O2_CONTROL || SI_O2_CONTROL) arm(TM_SHIFT, vxm.cur + CYC(edges) / 2);
    else if (SO_T2_RATE || SO_T2_CONTROL || SI_T2_CONTROL) {
        if (edges == 7 && SO_T2_RATE) return;   // (a read leaves the free-running shifter alone)
        arm(TM_SHIFT, vxm.cur + CYC(vxm.t2ll + 2) / 2);
    } else vxm.tm[TM_SHIFT].on = false;
}

static void VX_HOT timer_fire(int k) {
    switch (k) {
    case TM_T1:
        if (vxm.acr & 0x40) {
            if (T1_VALUE > 0) vxm.t1_pb7 = !vxm.t1_pb7;
            arm(TM_T1, vxm.cur + CYC(T1_VALUE + IFR_DELAY));
        } else {
            vxm.t1_pb7 = 1;
            vxm.t1_active = 0;
            vxm.time1 = vxm.cur;
            vxm.tm[TM_T1].on = false;
        }
        if (vxm.acr & 0x80) output_pb();
        set_int(INT_T1);
        break;
    case TM_T2:
        vxm.t2_active = 0;
        vxm.time2 = vxm.cur;
        vxm.tm[TM_T2].on = false;
        set_int(INT_T2);
        break;
    case TM_SHIFT:
        vxm.tm[TM_SHIFT].on = false;
        vxm.out_cb1 ^= 1;
        if (SO_T2_RATE || SO_T2_CONTROL || SO_O2_CONTROL) shift_out();
        else if (SI_T2_CONTROL || SI_O2_CONTROL) shift_in();
        if (SO_T2_RATE || vxm.shift_counter < 15) {
            if (SI_O2_CONTROL || SO_O2_CONTROL) arm(TM_SHIFT, vxm.cur + CYC(1));
            else if (SO_T2_RATE || SO_T2_CONTROL || SI_T2_CONTROL) arm(TM_SHIFT, vxm.cur + CYC(vxm.t2ll + 2) / 2);
        }
        break;
    case TM_SHIFT_IRQ:
        vxm.tm[TM_SHIFT_IRQ].on = false;
        set_int(INT_SR);
        break;
    default:                        // TM_CA2: the end of a CA2 pulse
        vxm.tm[TM_CA2].on = false;
        vxm.out_ca2 = 1;
        via_ca2_w(1);
        break;
    }
}

// everything due by t, in order
static void VX_HOT events_to(vt_t t) {
    while (vxm.next <= t) {
        // the soonest (the one set first, of two at the same time), and the soonest of the rest
        int best = -1;
        vt_t at = VT_NEVER, other = VT_NEVER;
        uint32_t seq = 0;
        for (int k = 0; k < TM_N; k++) {
            if (!vxm.tm[k].on) continue;
            if (vxm.tm[k].at < at || (vxm.tm[k].at == at && (int32_t)(vxm.tm[k].seq - seq) < 0)) {
                other = at;
                best = k;
                at = vxm.tm[k].at;
                seq = vxm.tm[k].seq;
            } else if (vxm.tm[k].at < other) {
                other = vxm.tm[k].at;
            }
        }
        if (vxm.fifo_r != vxm.fifo_w) {
            vt_t fat = vxm.fifo[vxm.fifo_r].at;
            if (fat < at || (fat == at && (int32_t)(vxm.fifo[vxm.fifo_r].seq - seq) < 0)) {
                other = at;
                best = TM_N;
                at = fat;
            } else if (fat < other) {
                other = fat;
            }
        }
        if (best < 0) { vxm.next = VT_NEVER; break; }
        if (at > t) { vxm.next = at; break; }
        vxm.cur = at;
        vxm.stats.events++;
        if (best == TM_N) {
            fifo_fire();
        } else if (best == TM_SHIFT && SO_O2_CONTROL) {
            // The shift register clocked by the CPU's clock, an edge a cycle
            // (text, and every patterned line): its edges up to t, or to the
            // next thing due, in one go. (timer_fire's TM_SHIFT, for this mode.)
            vt_t limit = other <= t ? other - 1 : t;
            for (;;) {
                vxm.out_cb1 ^= 1;
                if (vxm.shift_counter & 1) {
                    if (vxm.shift_counter == 15) text_byte();
                    vxm.out_cb2 = (vxm.sr >> 7) & 1;
                    vxm.sr = (uint8_t)(vxm.sr << 1 | vxm.out_cb2);
                    if (vxm.out_cb2 != vxm.cb2) via_cb2_w(vxm.out_cb2);
                } else if (vxm.shift_counter == 0) {
                    set_int(INT_SR);
                }
                vxm.shift_counter = (vxm.shift_counter - 1) & 15;
                if (vxm.shift_counter == 15) { vxm.tm[TM_SHIFT].on = false; break; }
                at += CYC(1);
                if (at > limit) { arm(TM_SHIFT, at); break; }
                vxm.cur = at;
            }
        } else {
            timer_fire(best);
        }
        vxm.next = 0;                 // (found again on the next pass)
    }
    vxm.cur = t;
}

// The time of the bus cycle now running, and the events due before it.
//
// What falls due on that very cycle is MAME's to order, and it doesn't
// always order it the same way: its CPU's time inside a timeslice and its
// timers' times are rounded to the attosecond differently, so a timer that
// ends on the cycle its flag is read comes out a hair before the read or a
// hair after, by where the timeslice began. test/trace.sh shows what it
// mostly does, and that is done here: the read doesn't see the timer
// (timer 2 at the end of a refresh, a long timer 1 at the end of a line:
// hundreds of each, all that way), unless it is a short timer 1 (a
// patterned line's, a dot's: thousands that way, a handful the other).
// Every trace that parts from MAME's parts at one of that handful.
static inline vt_t bus_time(void) { return CYC((int32_t)(uint32_t)(m6809_now(&vxcpu) - vxm.base) + (int32_t)vxsub - 1); }

#define TIE_SHORT 50               // a timer 1 shorter than this is seen at a tie
static inline void bus_events(void) {
    vt_t t = bus_time();
    events_to(t - 1);
    if (vxm.tm[TM_T1].on && vxm.tm[TM_T1].at == t && !(vxm.acr & 0x40) && T1_VALUE < TIE_SHORT) {
        vxm.cur = t;
        timer_fire(TM_T1);
    }
    vxm.cur = t;
}

static uint16_t VX_HOT counter1(void) {
    if (vxm.t1_active) return (uint16_t)((vxm.tm[TM_T1].at - vxm.cur) / 4 - IFR_DELAY);
    return (uint16_t)(0xFFFF - (vxm.cur - vxm.time1) / 4 + 1);     // (one more than its source says: MAME's, in Spike's trace)
}

static uint8_t VX_HOT via_read(unsigned reg) {
    bus_events();
    vxm.stats.via_reads++;
    uint8_t val = 0;
    switch (reg & 15) {
    case 0:
        val = input_pb();
        clear_int(INT_CB1 | ((vxm.pcr & 0xA0) != 0x20 ? INT_CB2 : 0));
        break;
    case 1:
        val = input_pa();
        clear_int(INT_CA1 | ((vxm.pcr & 0x0A) != 0x02 ? INT_CA2 : 0));
        if (vxm.out_ca2 && ((vxm.pcr & 0x0E) == 0x0A || (vxm.pcr & 0x0C) == 0x08)) {
            vxm.out_ca2 = 0;
            via_ca2_w(0);
        }
        if ((vxm.pcr & 0x0E) == 0x0A) arm(TM_CA2, vxm.cur + CYC(1));
        break;
    case 15: val = input_pa(); break;
    case 2: val = vxm.ddr_b; break;
    case 3: val = vxm.ddr_a; break;
    case 4:
        clear_int(INT_T1);
        val = (uint8_t)counter1();
        break;
    case 5: val = (uint8_t)(counter1() >> 8); break;
    case 6: val = vxm.t1ll; break;
    case 7: val = vxm.t1lh; break;
    case 8:
    case 9: {
        uint16_t c;
        if ((reg & 15) == 8) clear_int(INT_T2);
        if (vxm.t2_active && vxm.tm[TM_T2].on) c = (uint16_t)((vxm.tm[TM_T2].at - vxm.cur) / 4);
        else if (vxm.acr & 0x20) c = (uint16_t)T2_VALUE;
        else c = (uint16_t)(0x10000 - (((vxm.cur - vxm.time2) / 4) & 0xFFFF) - 1);
        val = (reg & 15) == 8 ? (uint8_t)c : (uint8_t)(c >> 8);
        break;
    }
    case 10:
        val = vxm.sr;
        shift_start(7);
        break;
    case 11: val = vxm.acr; break;
    case 12: val = vxm.pcr; break;
    case 13: val = vxm.ifr; break;
    default: val = vxm.ier | 0x80; break;
    }
    return val;
}

static void VX_HOT via_write(unsigned reg, uint8_t data) {
    bus_events();
    vxm.stats.via_writes++;
    switch (reg & 15) {
    case 0:
        vxm.out_b = data;
        if (vxm.ddr_b != 0) output_pb();
        clear_int(INT_CB1 | ((vxm.pcr & 0xA0) != 0x20 ? INT_CB2 : 0));
        if (vxm.out_cb2 && ((vxm.pcr & 0xE0) == 0xA0 || (vxm.pcr & 0xC0) == 0x80)) {
            vxm.out_cb2 = 0;
            via_cb2_w(0);
        }
        break;
    case 1:
        vxm.out_a = data;
        if (vxm.ddr_a != 0) output_pa();
        clear_int(INT_CA1 | ((vxm.pcr & 0x0A) != 0x02 ? INT_CA2 : 0));
        if (vxm.out_ca2 && ((vxm.pcr & 0x0E) == 0x0A || (vxm.pcr & 0x0C) == 0x08)) {
            vxm.out_ca2 = 0;
            via_ca2_w(0);
        }
        if ((vxm.pcr & 0x0E) == 0x0A) arm(TM_CA2, vxm.cur + CYC(1));
        break;
    case 15:
        vxm.out_a = data;
        if (vxm.ddr_a != 0) output_pa();
        break;
    case 2:
        if (data != vxm.ddr_b) {
            vxm.ddr_b = data;
            output_pb();
        }
        break;
    case 3:
        if (data != vxm.ddr_a) {
            vxm.ddr_a = data;
            output_pa();
        }
        break;
    case 4:
    case 6: vxm.t1ll = data; break;
    case 7:
        vxm.t1lh = data;
        clear_int(INT_T1);
        break;
    case 5:
        vxm.t1lh = data;
        clear_int(INT_T1);
        vxm.t1_pb7 = 0;
        if (vxm.acr & 0x80) output_pb();
        arm(TM_T1, vxm.cur + CYC(T1_VALUE + IFR_DELAY));
        vxm.t1_active = 1;
        break;
    case 8: vxm.t2ll = data; break;
    case 9:
        vxm.t2lh = data;
        clear_int(INT_T2);
        if (!(vxm.acr & 0x20)) arm(TM_T2, vxm.cur + CYC(T2_VALUE + IFR_DELAY));
        else vxm.time2 = vxm.cur;
        vxm.t2_active = 1;
        // the game starts its refresh timer again: the picture so far is one refresh
        vxm.stats.t2_starts++;
        if (vxm.cur - vxm.refresh_at >= CYC(REFRESH_MIN)) end_refresh();
        break;
    case 10:
        vxm.sr = data;
        shift_start(6);
        break;
    case 12:
        vxm.pcr = data;
        if ((data & 0x0C) == 0x0C && vxm.out_ca2 != ((data & 0x02) >> 1)) {
            vxm.out_ca2 = (data & 0x02) >> 1;
            via_ca2_w(vxm.out_ca2);
        }
        if ((data & 0xC0) == 0xC0 && vxm.out_cb2 != ((data & 0x20) >> 5)) {
            vxm.out_cb2 = (data & 0x20) >> 5;
            via_cb2_w(vxm.out_cb2);
        }
        break;
    case 11: {
        uint16_t c1 = counter1();
        vxm.acr = data;
        output_pb();
        if (SR_DISABLED || SI_EXT_CONTROL || SO_EXT_CONTROL) vxm.tm[TM_SHIFT].on = false;
        if (vxm.acr & 0x40) {
            arm(TM_T1, vxm.cur + CYC(c1 + IFR_DELAY));
            vxm.t1_active = 1;
        }
        if (SI_T2_CONTROL || SI_O2_CONTROL || SI_EXT_CONTROL) {
            vxm.out_cb2 = 1;
            via_cb2_w(1);
        }
        break;
    }
    case 14:
        if (data & 0x80) vxm.ier |= data & 0x7F;
        else vxm.ier &= (uint8_t)~(data & 0x7F);
        output_irq();
        break;
    default:                        // 13
        clear_int(data & 0x7F);
        break;
    }
    // with interrupts on, the run is cut so the next one ends at the VIA's next event
    if (vxm.ier & 0x7F) m6809_stop(&vxcpu);
}

// ---- the CPU's bus ---------------------------------------------------------------------
static inline __attribute__((always_inline)) uint8_t bus_rd(uint16_t a) {
    if (a >= 0xE000) return vxm.rom[a & 0x1FFF];
    if (a < 0x8000) return vxm.cart[vxm.cart_at + a];
    if ((a & 0xF800) == 0xC800) return vxm.ram[a & 0x3FF];
    if ((a & 0xF800) == 0xD000) return via_read(a);
    return 0;
}

static inline __attribute__((always_inline)) void bus_wr(uint16_t a, uint8_t v) {
    if ((a & 0xF800) == 0xC800) vxm.ram[a & 0x3FF] = v;
    else if ((a & 0xF800) == 0xD000) via_write(a, v);
    else if (a < 0x8000 && vxm.cart_sram) vxm.cart[a & (vxm.cart_size - 1)] = v;
}

#ifdef VX_TRACE
void VX_TRACE(const m6809_t *c);
#define M6809_TRACE(c) (vxsub = 0, VX_TRACE(c))
#else
#define M6809_TRACE(c) (vxsub = 0)        // (the core's hook before each instruction: the bus cycles start again)
#endif
#define M6809_HOT VX_HOT
#define M6809_NAME vx6809
// (functions, so two fetches in one expression each count)
static uint8_t __attribute__((noinline)) VX_HOT cpu_rd(uint16_t a) { vxsub++; return bus_rd(a); }
static void __attribute__((noinline)) VX_HOT cpu_wr(uint16_t a, uint8_t v) { vxsub++; bus_wr(a, v); }
#define M6809_FETCH(a) cpu_rd(a)
#define M6809_RD(a) cpu_rd(a)
#define M6809_WR(a, v) cpu_wr(a, v)
#define M6809_DUMMY(a) ((void)vxsub++)
#define M6809_DUMMY_VMA(n) ((void)(vxsub += (unsigned)(n)))
#include "Nabu6809.inl"

// ---- the machine ---------------------------------------------------------------------
static void vx_init(uint32_t cart_size, uint16_t seed) {
    uint32_t size = cart_size > VX_CART_MAX ? VX_CART_MAX : cart_size;
    if (!size) {
        memset(vxm.cart, 0, sizeof vxm.cart);                   // (MAME's empty slot reads 0)
    } else {
        if (size < 0x8000) memset(vxm.cart + size, 0xFF, 0x8000 - size);
        else if (size > 0x8000) memset(vxm.cart + size, 0xFF, VX_CART_MAX - size);
        if (size <= 0x8000) memset(vxm.cart + 0x8000, 0xFF, 0x8000);
    }
    vxm.cart_size = size;
    vxm.cart_banked = size > 0x8000;
    vxm.cart_sram = size && !memcmp(vxm.cart + 6, "SRAM", 4);
    if (vxm.cart_sram) {                                      // (its size as a mask: a power of two)
        uint32_t p = 0x1000;
        while (p < size) p <<= 1;
        vxm.cart_size = p;
    }
    memset(vxm.ram, 0, sizeof vxm.ram);
    vxm.ram[0x7E] = (uint8_t)(seed | 1);
    vxm.ram[0x7F] = (uint8_t)(seed >> 8 | 1);
    for (int k = 0; k < 4; k++) vxm.pot[k] = 0x80;
    vxm.buttons = 0xFF;
    vx_reset();
}

static void vx_reset(void) {
    vxm.base = m6809_now(&vxcpu);
    memset((uint8_t *)&vxm + offsetof(__typeof__(vxm), out_a), 0, offsetof(__typeof__(vxm), vec) - offsetof(__typeof__(vxm), out_a));
    vxm.cur = 0;
    vxm.next = VT_NEVER;
    vxm.vector_start = vxm.cur;
    vxm.refresh_at = vxm.cur;
    vxm.dac_next = vxm.cur;
    vxm.dac_level = 0x80;
    vxm.txt_row = 0xFF;
    vxm.dac_rest = 0x80 << 8;
    vxm.cart_at = vxm.cart_banked ? 0x8000u : 0;    // (MAME: bank 1 until PB6 says)
    vxm.x_int = 200 << 16;
    vxm.y_int = 150 << 16;
    vxm.last_x = vxm.x_int;
    vxm.last_y = vxm.y_int;
    vxm.t1ll = 0xF3; vxm.t1lh = 0xB5; vxm.t2ll = 0xFF; vxm.t2lh = 0xFF;
    vxm.time1 = vxm.time2 = vxm.cur;
    // MAME's via6522_device::device_reset
    vxm.out_ca2 = vxm.out_cb1 = vxm.out_cb2 = 1;
    vxm.t1_pb7 = 1;
    output_pa();
    output_pb();
    via_ca2_w(1);
    via_cb2_w(1);
    memset(vxm.ay, 0, sizeof vxm.ay);
    vxcpu.pending = 0;
    vxsub = 0;
    vx6809_reset(&vxcpu);
}

static void vx_inputs(const vx_inputs_t *in) {
    vxm.pot[0] = (uint8_t)(0x80 + in->x[0]);
    vxm.pot[1] = (uint8_t)(0x80 + in->y[0]);
    vxm.pot[2] = (uint8_t)(0x80 + in->x[1]);
    vxm.pot[3] = (uint8_t)(0x80 + in->y[1]);
    vxm.buttons = (uint8_t)~in->buttons;
}

// the VIA's next event that can raise an interrupt the game has asked for
static vt_t VX_HOT next_irq(void) {
    vt_t t = VT_NEVER;
    if ((vxm.ier & INT_T1) && vxm.tm[TM_T1].on && vxm.tm[TM_T1].at < t) t = vxm.tm[TM_T1].at;
    if ((vxm.ier & INT_T2) && vxm.tm[TM_T2].on && vxm.tm[TM_T2].at < t) t = vxm.tm[TM_T2].at;
    if (vxm.ier & INT_SR) {
        if (vxm.tm[TM_SHIFT].on && vxm.tm[TM_SHIFT].at < t) t = vxm.tm[TM_SHIFT].at;
        if (vxm.tm[TM_SHIFT_IRQ].on && vxm.tm[TM_SHIFT_IRQ].at < t) t = vxm.tm[TM_SHIFT_IRQ].at;
    }
    return t;
}

// Time 0 moved up to near now (by a multiple of 65,536 cycles: the timers'
// counts when they aren't running go by the time since they stopped, modulo
// that). What happened long ago is kept as long ago, no further back than
// the times can tell.
static void rebase(void) {
    const vt_t k = vxm.cur & ~((1 << 20) - 1), old = 1 << 28;
    vxm.base += (uint32_t)k / 4;
    vxm.cur -= k;
    if (vxm.next != VT_NEVER) vxm.next -= k;
    for (int i = 0; i < TM_N; i++)
        if (vxm.tm[i].on) vxm.tm[i].at -= k;
    for (uint8_t r = vxm.fifo_r; r != vxm.fifo_w; r = (uint8_t)((r + 1) % FIFO_N)) vxm.fifo[r].at -= k;
    vt_t *t[] = {&vxm.time1, &vxm.time2};
    for (int i = 0; i < 2; i++) {
        *t[i] -= k;
        if (vxm.cur - *t[i] > old) *t[i] += ((vxm.cur - *t[i] - old / 2) >> 18) << 18;
    }
    vt_t *c[] = {&vxm.vector_start, &vxm.refresh_at, &vxm.txt_last, &vxm.env_at, &vxm.dac_next};
    for (int i = 0; i < 5; i++) {
        *c[i] -= k;
        if (vxm.cur - *c[i] > old) *c[i] = vxm.cur - old;
    }
}

// MAME's 6809 takes an interrupt whose timer ended on an instruction's last
// cycle one instruction later (Spike's trace): the line is looked at a cycle
// after the timer.
#define VX_IRQ_LAG 1

static void VX_HOT vx_run(uint32_t cycles) {
    uint64_t target = m6809_now(&vxcpu) + cycles;
    for (;;) {
        uint64_t now = m6809_now(&vxcpu);
        if (now >= target) break;
        int64_t n = (int64_t)(target - now);
        if (vxm.ier & 0x7F) {
            vt_t t = next_irq();
            if (t != VT_NEVER) {
                int64_t to = (t + 3) / 4 + VX_IRQ_LAG - (int64_t)(now - vxm.base);
                if (to < 1) to = 1;
                if (to < n) n = to;
            }
        }
        // The 6809 waiting in CWAI with its registers stacked, and the
        // interrupt there: the core charges an interrupt's whole entry (19
        // cycles), MAME the vector's fetch (4: test/trace.sh, Bedlam). That
        // entry alone is run, and the difference taken back.
        bool cwai = vxcpu.wait == 2 && vxcpu.irq;
        vx6809_run(&vxcpu, cwai ? 1 : (int)n);
        if (cwai && !vxcpu.wait) vxcpu.end -= 15;
        vxsub = 1;                    // (bus_time() is now itself)
        events_to(bus_time() - CYC(VX_IRQ_LAG));
    }
    events_to(bus_time());
    dac_to(vxm.cur);
    if (vxm.cur - vxm.refresh_at >= CYC(REFRESH_MAX)) end_refresh();    // a game that leaves timer 2 alone
    if (vxm.cur > (1 << 29)) rebase();
}

static void vx_ay(vx_ay_t *ay) {
    memcpy(ay->reg, vxm.ay, 16);
    // the envelope: 16 steps a ramp, a step every 16 x its period cycles
    uint32_t period = (uint32_t)(vxm.ay[11] | vxm.ay[12] << 8);
    if (!period) period = 1;
    uint32_t step = (uint32_t)((vxm.cur - vxm.env_at) / 4) / (16 * period);
    unsigned shape = vxm.ay[13] & 15, level;
    bool attack = shape & 4;
    if (step < 16) {
        level = attack ? (unsigned)step : 15 - (unsigned)step;
    } else if (!(shape & 8) || (shape & 1)) {       // one ramp, then held: at 0, or (shapes 11 and 13) at the top
        level = (shape & 8) && ((shape & 2) ? !attack : attack) ? 15 : 0;
    } else {                                        // repeating: a saw (8, 12) or a triangle (10, 14)
        bool up = attack;
        if ((shape & 2) && ((step >> 4) & 1)) up = !up;
        level = up ? (unsigned)(step & 15) : 15 - (unsigned)(step & 15);
    }
    ay->env = (uint8_t)level;
}

static int vx_samples(int16_t *out, int max, bool *playing) {
    int n = vxm.nsamples > max ? max : vxm.nsamples;
    memcpy(out, vxm.samples + vxm.nsamples - n, (size_t)n * sizeof out[0]);
    vxm.nsamples = 0;
    // something is playing while the level moves a few hundred times a second
    if (vxm.dac_moves >= 8) vxm.dac_playing = 4;
    else if (vxm.dac_playing) vxm.dac_playing--;
    vxm.dac_moves = 0;
    *playing = vxm.dac_playing != 0;
    if (!*playing) memset(out, 0, (size_t)n * sizeof out[0]);
    return n;
}

static void vx_stats(vx_stats_t *s) {
    *s = vxm.stats;
    s->cycles = m6809_now(&vxcpu);
    s->pc = vxcpu.pc;
}

static uint8_t vx_peek(uint16_t a) {
    if (a >= 0xE000) return vxm.rom[a & 0x1FFF];
    if (a < 0x8000) return vxm.cart[vxm.cart_at + a];
    if ((a & 0xF800) == 0xC800) return vxm.ram[a & 0x3FF];
    return 0;
}

#undef VT_NEVER
#undef CYC
#undef ANALOG_DELAY
#undef INT_PER_CLOCK
#undef IFR_DELAY
#undef REFRESH_MIN
#undef REFRESH_MAX
#undef FIFO_N
#undef NZ1
#undef NZ4
#undef NZ16
#undef NZ64
#undef T1_VALUE
#undef T2_VALUE
#undef SR_MODE
#undef SR_DISABLED
#undef SI_T2_CONTROL
#undef SI_O2_CONTROL
#undef SI_EXT_CONTROL
#undef SO_T2_RATE
#undef SO_T2_CONTROL
#undef SO_O2_CONTROL
#undef SO_EXT_CONTROL
#undef TIE_SHORT
