// SPDX-License-Identifier: BSD-3-Clause
// gg.c -- the Galaga board on lib/sched, lib/z80 and the MB88 core (gg.h).
//
// Ported from MAME 0.288, BSD-3-Clause, by the Parrot Cart contributors:
// galaga.cpp (Nicola Salmoria), namco06.cpp and namco51.cpp (Mike Harris,
// Aaron Giles), namco54.cpp (Aaron Giles), starfield_05xx.cpp (Robert
// Hildinger), 74259.cpp (AJR), and watchdog.cpp and screen.cpp's timing
// (Aaron Giles). THIRD-PARTY.md has the details.
#include "gg.h"

#include <string.h>

#include "ggsnd.h"
#include "mb88.h"
#include "sched/sched.h"
#include "z80/gz80.h"

#ifndef GG_HOT
#if defined(__arm__)
#define GG_HOT __attribute__((section(".time_critical.gg")))   // (in RAM either way: porting.md)
#else
#define GG_HOT
#endif
#endif

gg_roms_t gg_rom;
uint8_t gg_in0 = 0xff, gg_in1 = 0xff, gg_dswa = 0xf7, gg_dswb = 0x97;
uint32_t gg_frames;
gg_stats_t gg_stats;
void (*gg_vblank_hook)(const gg_pic_t *pic);
void (*gg_tap_hook)(const char *name, unsigned addr, unsigned data, uint32_t sec, int64_t attos);
void (*gg_trace_hook)(int cpu);

// ---- memory ------------------------------------------------------------------------------
static uint8_t vram[0x800], ram1[0x400], ram2[0x400], ram3[0x400];
static uint8_t zero_page[256];          // unmapped and unloaded reads: 0
static uint8_t sink_page[256];          // ROM and unmapped writes: dropped

enum { D_MAIN, D_SUB, D_SUB2, D_51, D_54, D_N };   // MAME's device order
enum {
    L_MAIN_IRQ, L_MAIN_NMI, L_SUB_IRQ, L_SUB_RESET, L_SUB2_RESET, L_SUB2_NMI,
    L_51_RESET, L_51_IRQ, L_51_TC, L_54_RESET, L_54_IRQ, L_N
};

static mb88_t m51, m54;
static int tm_ser[2];                   // the MCUs' serial timers
static GG_HOT void mcu_serial(mb88_t *m, uint8_t newpio);

// ---- the board's state -------------------------------------------------------------------
static uint8_t misc_q, video_q;         // the two LS259s' outputs
static bool main_irq_mask, sub_irq_mask, sub2_nmi_mask;
static uint8_t wd_counter;
static uint8_t n06_control;
static bool n06_timer_state, n06_read_stretch;
static uint8_t n51_portO, n51_rw;
static uint8_t n54_cmd;
static uint16_t star_pos;               // the LFSR's place in its sequence (0: the seed)
static uint8_t star_on, star_a, star_b;
static uint16_t star_pre, star_post;
static gg_pic_t pic;

// the screen: set_raw(6.144 MHz, 384, 0, 288, 264, 0, 224), as screen.cpp works it out
#define PIX_ATTOS ((int64_t)(SCHED_SEC / 6144000))
#define FRAME_ATTOS (PIX_ATTOS * 384 * 264)
#define SCAN_ATTOS (FRAME_ATTOS / 264)
#define VBLANK_ATTOS (SCAN_ATTOS * (264 - 224))
static sched_time_t vblank_start_time;
static int tm_snd, tm_vb_begin, tm_vb_end, tm_scan0, tm_n06, tm_cpu3;

// ---- the CPUs ----------------------------------------------------------------------------
static GG_HOT uint8_t gg_rd(int cpu, uint16_t a);
static GG_HOT void gg_wr(int cpu, uint16_t a, uint8_t d);
static GG_HOT int gg_irq_vector(int cpu);

#define GZ80_CPUS 3
#define GZ80_RD(cpu, a) gg_rd(cpu, a)
#define GZ80_WR(cpu, a, d) gg_wr(cpu, a, d)
#define GZ80_IRQ_VECTOR(cpu) gg_irq_vector(cpu)
#ifndef GZ80_NO_TRACE
#define GZ80_TRACE(cpu) do { if (gg_trace_hook) gg_trace_hook(cpu); } while (0)
#endif
// the wait loops (lib/z80/README.md, "Wait loops"): each CPU spends most
// of its time in one
//   main 038d  LD A,(9201) / DEC A / JR Z  (waits for the IRQ's flag) 29 a turn
//        0540, 1337, 0414  LD A,(HL) / AND A / JR NZ  (waits for the IRQ
//              to count a timer at (HL) down)  23
//   sub  05b1  LD SP,9100 / JP 05b1        (all its work is in the IRQ)  20
//   sub2 00b9  JR 00b9                     (all its work is in the NMI)  12
//   sub  0596, sub2 00a4  LD A,(DE) / AND A / JR NZ  (at power-on, after
//              their ROM checks: wait for the main CPU to clear 9100 or
//              9101, about a fifth of a second)  23
// and the LDIRs that copy the sprites' RAM each frame, 64 bytes three
// times on the main CPU (0836, 0840, 084a) and on the sub (05cd, 05d7,
// 05e1), 21 cycles a byte: the bytes the slice has room for are copied at
// once (gg_ldir).
// GZ80_IDLE_IF looks at each instruction, so it's a table of the loops'
// PCs' low bytes, a bit for each CPU; gg_idle finds the loop.
#ifndef GG_NO_IDLE
#define GG_LOOPS 14
#define GG_DE0 6                        // idle_at's LD A,(DE) loops from here on (taken with DE at the flag)
#define GG_LDIR0 8                      // idle_at's LDIRs from here on
static const struct { uint8_t cpu; uint16_t top; } idle_at[GG_LOOPS] = {
    {0, 0x038d}, {0, 0x0540}, {0, 0x1337}, {0, 0x0414}, {1, 0x05b1}, {2, 0x00b9}, {1, 0x0596}, {2, 0x00a4},
    {0, 0x0836}, {0, 0x0840}, {0, 0x084a}, {1, 0x05cd}, {1, 0x05d7}, {1, 0x05e1}};
static uint8_t idle_lo[256];
static GG_HOT void gg_idle(int cpu, uint16_t pc);
#define GZ80_IDLE_IF(cpu, pc) (idle_lo[(pc) & 0xff] >> (cpu) & 1)
#define GZ80_IDLE(cpu, pc) gg_idle(cpu, pc)
#endif
#include "z80/gz80.c"

#ifndef GG_NO_IDLE
static bool n51_idle_ok;                // the 51XX's loop (below) is in its ROM
static gz80_wait_t idle_loop[GG_LOOPS];
uint32_t gg_idle_turns[3];
uint32_t gg_ldir_bytes;
// An LDIR at its start (each byte's turn starts there again): all but its
// last byte, as many as the slice has room for, copied here. Each turn
// reads (HL), writes (DE), counts HL and DE up and BC down, R on 2, and
// goes round with WZ the LDIR's PC + 1; the core makes the last byte, and
// with it the flags. Only where every byte is in a page (no handler).
static GG_HOT void gg_ldir(int cpu, uint16_t pc) {
    zstate_t *z = zs(cpu);
    const uint16_t bc = z->bc.w, hl = z->hl.w, de = z->de.w;
    if (bc < 2) return;                             // the last byte (or 65536 of them) to the core
    const unsigned n = bc - 1u;
    for (unsigned a = hl >> 8; ; a = (a + 1) & 0xff) {
        if (!gz80_rd_page[cpu][a]) return;
        if (a == (unsigned)((hl + n - 1) & 0xffff) >> 8) break;
    }
    for (unsigned a = de >> 8; ; a = (a + 1) & 0xff) {
        if (!gz80_wr_page[cpu][a]) return;
        if (a == (unsigned)((de + n - 1) & 0xffff) >> 8) break;
    }
    const int k = gz80_idle_skip(cpu, 4 + 4 + 3 + 3 + 2 + 5, 2, (int)n);
    for (int i = 0; i < k; i++) {
        const uint16_t s = (uint16_t)(hl + i), d = (uint16_t)(de + i);
        gz80_wr_page[cpu][d >> 8][d & 0xff] = gz80_rd_page[cpu][s >> 8][s & 0xff];
    }
    if (k <= 0) return;
    z->hl.w = (uint16_t)(hl + k);
    z->de.w = (uint16_t)(de + k);
    z->bc.w = (uint16_t)(bc - k);
    z->wz.w = (uint16_t)(pc + 1);
    gg_ldir_bytes += (uint32_t)k;
}
// idle_at's entry for the CPU's PC, or -1 (a PC whose low byte only is a loop's)
static inline int idle_find(int cpu, uint16_t pc) {
    switch (cpu << 16 | pc) {
    case 0 << 16 | 0x038d: return 0;
    case 0 << 16 | 0x0540: return 1;
    case 0 << 16 | 0x1337: return 2;
    case 0 << 16 | 0x0414: return 3;
    case 1 << 16 | 0x05b1: return 4;
    case 2 << 16 | 0x00b9: return 5;
    case 1 << 16 | 0x0596: return 6;
    case 2 << 16 | 0x00a4: return 7;
    case 0 << 16 | 0x0836: return 8;
    case 0 << 16 | 0x0840: return 9;
    case 0 << 16 | 0x084a: return 10;
    case 1 << 16 | 0x05cd: return 11;
    case 1 << 16 | 0x05d7: return 12;
    case 1 << 16 | 0x05e1: return 13;
    default: return -1;
    }
}
static GG_HOT void gg_idle(int cpu, uint16_t pc) {
    const int i = idle_find(cpu, pc);
    if (i < 0) return;
    if (i >= GG_LDIR0) gg_ldir(cpu, pc);
    else if (i < GG_DE0 || zs(cpu)->de.w == idle_loop[i].addr) gg_idle_turns[cpu] += (uint32_t)gz80_idle_wait(cpu, &idle_loop[i]);
}
// from the ROMs' bytes: another set's code elsewhere gives turn 0 (nothing taken)
static void idle_init(void) {
    static const uint8_t main_loop[] = {0x3a, 0x01, 0x92, 0x3d, 0x28, 0xfa}, sub_loop[] = {0x31, 0x00, 0x91, 0xc3, 0xb1, 0x05};
    memset(idle_loop, 0, sizeof idle_loop);
    if (!memcmp(gg_rom.main + 0x038d, main_loop, sizeof main_loop))
        idle_loop[0] = (gz80_wait_t){.turn = 13 + 4 + 12, .r = 3, .reads = GZ80_WAIT_READS_NN, .addr = 0x9201,
                                    .mask = 0xff, .cmp = 0x01, .round_if_z = 1};
    for (int i = 1; i < 4; i++) gz80_wait_loop(gg_rom.main + idle_at[i].top, 8, &idle_loop[i]);
    if (!memcmp(gg_rom.sub + 0x05b1, sub_loop, sizeof sub_loop)) idle_loop[4] = (gz80_wait_t){.turn = 10 + 10, .r = 2};
    gz80_wait_loop(gg_rom.sub2 + 0x00b9, 8, &idle_loop[5]);
    static const uint8_t de_loop[] = {0x1a, 0xa7, 0x20, 0xfc};     // LD A,(DE) / AND A / JR NZ: as LD A,(nn) with DE's nn
    for (int i = GG_DE0; i < GG_LDIR0; i++)
        if (!memcmp((idle_at[i].cpu == 1 ? gg_rom.sub : gg_rom.sub2) + idle_at[i].top, de_loop, sizeof de_loop))
            idle_loop[i] = (gz80_wait_t){.turn = 7 + 4 + 12, .r = 3, .reads = GZ80_WAIT_READS_NN, .into_a = 1,
                                        .addr = (uint16_t)(0x9100 + (idle_at[i].cpu == 2)), .mask = 0xff, .cmp = 0, .round_if_z = 0};
    for (int i = GG_LDIR0; i < GG_LOOPS; i++) {     // LDIR, ED B0
        const uint8_t *p = (idle_at[i].cpu ? gg_rom.sub : gg_rom.main) + idle_at[i].top;
        idle_loop[i].turn = p[0] == 0xed && p[1] == 0xb0;
    }
    memset(idle_lo, 0, sizeof idle_lo);
    for (int i = 0; i < GG_LOOPS; i++) {
        if (idle_find(idle_at[i].cpu, idle_at[i].top) != i) idle_loop[i].turn = 0;   // (the two tables agree)
        idle_loop[i].at = (uint64_t)1 << 63;
        if (idle_loop[i].turn) idle_lo[idle_at[i].top & 0xff] |= (uint8_t)(1 << idle_at[i].cpu);
    }
    static const uint8_t n51_loop[] = {0x16, 0x2e, 0x68, 0x97, 0xc2};
    n51_idle_ok = !memcmp(gg_rom.mcu51 + 0x182, n51_loop, sizeof n51_loop);
}
#else
static void idle_init(void) {}
#endif

// the 51XX: K is the 06XX's R/W line and the O port's low bits, R0-R3 the
// inputs' nibbles; O goes back to the 06XX (through synchronize, as
// namco51.cpp's O_w)
static GG_HOT void cb_51_portO(int param) { n51_portO = (uint8_t)param; }
static inline uint8_t n51_r(int p) {
    switch (p & 3) {
    case 0: return gg_in0 & 0x0f;
    case 1: return gg_in0 >> 4;
    case 2: return gg_in1 & 0x0f;
    default: return gg_in1 >> 4;
    }
}
#ifdef GG_COUNT
extern uint32_t gg_count_mcu_pc[2][0x400];
#define MB88_TRACE(m) (gg_count_mcu_pc[(m) == &m54][(m)->PA << 6 | (m)->PC]++)
#endif
// The 51XX waits for its timer at 0182 (page 6, 02): TTLA / C / JPL 97 /
// JMP 02, 5 cycles a turn, round while the timer's low nibble is the
// nibble at X:Y. Nothing but the timer changes inside a slice, so the
// turns before its next count are taken at once (with the timer on its
// internal clock; on the TC line alone it can't count inside a slice).
// Each turn leaves A = TL, C 0, Z 1 and ST 1.
#ifndef GG_NO_IDLE
uint32_t gg_mcu_idle_turns;
static inline void n51_idle(mb88_t *m) {
    if (!m->in_irq && (m->pending_irq & m->pio)) return;   // an interrupt comes first
    if ((m->ram[((m->X << 4) + m->Y) & 0x3f] & 0x0f) != m->TL) return;   // this turn leaves
    int k = (m->icount - 1) / 5;
    if (m->pio & 0x80) {
        const int room = (31 - m->TP) / 5;                // turns before the prescaler counts the timer
        if (room < k) k = room;
    }
    if (k <= 0) return;
    m->icount -= 5 * k;
    if (m->pio & 0x80) m->TP = (uint8_t)(m->TP + 5 * k);
    m->A = m->TL;
    m->cf = 0;
    m->zf = 1;
    m->st = 1;
    gg_mcu_idle_turns += (uint32_t)k;
}
#define MB88_IDLE_IF(pc) ((pc) == (0x06 << 6 | 0x02) && n51_idle_ok)
#define MB88_IDLE(m) n51_idle(m)
#endif
#define MB88_NAME(x) n51_##x
#define MB88_API static __attribute__((noinline)) GG_HOT
#define MB88_ROM gg_rom.mcu51
#define MB88_K_R() ((uint8_t)((n51_rw << 3) | (n51_portO & 7)))
#define MB88_R_R(p) n51_r(p)
#define MB88_O_W(d, mask) sched_synchronize(cb_51_portO, (d))
#define MB88_SERIAL(m, p) mcu_serial(m, p)
#define MB88_SERIAL_REARM(m) mcu_serial(m, 0x20)
#include "mb88.inc"

// the 54XX: K is the command's high nibble, R0 its low one; O's two
// nibbles and R1 drive the discrete circuit's three inputs
static GG_HOT void n54_out(int ch, uint8_t v) {
    if (ggsnd_54xx_same(ch, v)) return;           // (ggsnd_54xx would do nothing)
    const sched_time_t now = sched_now();
    ggsnd_54xx(ch, v, now == 0 && sched_epoch() == 0 ? UINT64_MAX : sched_ticks(now, GGSND_DISC_HZ));
}
#ifdef GG_COUNT
#define MB88_TRACE(m) (gg_count_mcu_pc[(m) == &m54][(m)->PA << 6 | (m)->PC]++)
#endif
#define MB88_NAME(x) n54_##x
#define MB88_API static __attribute__((noinline)) GG_HOT
#define MB88_ROM gg_rom.mcu54
#define MB88_K_R() ((uint8_t)(n54_cmd >> 4))
#define MB88_R_R(p) ((p) == 0 ? (uint8_t)(n54_cmd & 0x0f) : 0)
#define MB88_R_W(p, d) do { if ((p) == 1) n54_out(2, (uint8_t)((d) & 0x0f)); } while (0)
#define MB88_O_W(d, mask) n54_out((mask) == 0x0f ? 0 : 1, (uint8_t)((mask) == 0x0f ? ((d) & 0x0f) : ((d) >> 4)))
#define MB88_SERIAL(m, p) mcu_serial(m, p)
#define MB88_SERIAL_REARM(m) mcu_serial(m, 0x20)
#include "mb88.inc"

// pio_enable's serial timer: from_hz(1.536 MHz / 6), or never
static GG_HOT void mcu_serial(mb88_t *m, uint8_t newpio) {
    const int t = tm_ser[m == &m54];
    gg_stats.serial++;
    if ((newpio & 0x30) == 0) sched_timer_adjust(t, SCHED_NEVER, m == &m54, SCHED_NEVER);
    else if ((newpio & 0x30) == 0x20) sched_timer_adjust(t, SCHED_HZ(256000), m == &m54, SCHED_HZ(256000));
    else gg_stats.serial_bad++;                     // MAME: a fatal error
}
static GG_HOT void tm_ser_cb(int which) {
    if (!mb88_serial_tick(which ? &m54 : &m51, 0))  // SI: the 51XX's and 54XX's aren't connected (0)
        sched_timer_adjust(tm_ser[which], SCHED_NEVER, which, SCHED_NEVER);
}

static void gg_cpu_reset(int d) {
    if (d < 3) gz80_reset(d);
    else mb88_reset(d == D_51 ? &m51 : &m54);
}

#define SCHED_CPUS D_N
#define SCHED_LINES L_N
#define SCHED_TIMERS 40
#ifdef GG_COUNT
uint64_t gg_count_runs[5], gg_count_cycles[5];
uint32_t gg_count_mcu_pc[2][0x400];
#define SCHED_RUN(d, n) (gg_count_runs[d]++, gg_count_cycles[d] += (uint64_t)(n), \
    (d) < 3 ? gz80_run((d), (n)) : (d) == D_51 ? n51_run(&m51, (n)) : n54_run(&m54, (n)))
#else
#define SCHED_RUN(d, n) ((d) < 3 ? gz80_run((d), (n)) : (d) == D_51 ? n51_run(&m51, (n)) : n54_run(&m54, (n)))
#endif
#define SCHED_ABORT(d) do { if ((d) < 3) gz80_abort(d); else mb88_abort((d) == D_51 ? &m51 : &m54); } while (0)
#define SCHED_DONE(d) ((d) < 3 ? gz80_done(d) : mb88_done((d) == D_51 ? &m51 : &m54))
#define SCHED_RESET(d) gg_cpu_reset(d)
#include "sched/sched.c"

static GG_HOT void set_main_irq(int s) { gz80_set_irq(0, s); }
static GG_HOT void set_main_nmi(int s) { gz80_set_nmi(0, s); }
static GG_HOT void set_sub_irq(int s) { gz80_set_irq(1, s); }
static GG_HOT void set_sub2_nmi(int s) { gz80_set_nmi(2, s); }
static GG_HOT void set_51_irq(int s) { mb88_set_irq(&m51, s); }
static GG_HOT void set_51_tc(int s) { mb88_set_tc(&m51, s); }
static GG_HOT void set_54_irq(int s) { mb88_set_irq(&m54, s); }

static GG_HOT int gg_irq_vector(int cpu) {
    if (cpu == 0) return sched_irq_ack(L_MAIN_IRQ);
    if (cpu == 1) return sched_irq_ack(L_SUB_IRQ);
    return 0xff;
}

static GG_HOT void tap(const char *name, unsigned a, unsigned d) {
    const sched_time_t t = sched_now();
    const int64_t sec = (int64_t)sched_epoch() + t / SCHED_SEC;
    int64_t at = t % SCHED_SEC;
    gg_tap_hook(name, a, d, (uint32_t)(at < 0 ? sec - 1 : sec), at < 0 ? at + SCHED_SEC : at);
}

// ---- the screen's timing (screen.cpp) ----------------------------------------------------
static GG_HOT sched_time_t time_until_pos(int vpos) {
    vpos += 264 - 224;
    vpos %= 264;
    sched_time_t target = (sched_time_t)vpos * SCAN_ATTOS;
    const sched_time_t cur = sched_now() - vblank_start_time;
    if (target <= cur + PIX_ATTOS / 2) target += FRAME_ATTOS;
    while (target <= cur) target += FRAME_ATTOS;
    return target - cur;
}

// ---- the starfield (starfield_05xx.cpp) --------------------------------------------------
// The LFSR runs 65,535 steps a lap, so its state is kept as a place in
// the lap and the draw finds the stars from a table of the lap's hits.
#define STAR_LAP 65535u
#define STAR_VIS (224u * 256u)
gg_star_t gg_stars[GG_STARS_MAX];
int gg_nstars;
static void stars_init(void) {
    uint16_t l = 0x7fff;
    gg_nstars = 0;
    for (uint32_t i = 0; i < STAR_LAP; i++) {
        if ((l & 0xfa14) == 0x7800 && gg_nstars < GG_STARS_MAX) {
            uint8_t c = (uint8_t)(((l >> 5) & 7) | ((l << 3) & 0x18) | ((l << 2) & 0x20));
            gg_stars[gg_nstars].at = (uint16_t)i;
            gg_stars[gg_nstars].set = (uint8_t)(((l >> 10) & 1) << 1 | ((l >> 8) & 1));
            gg_stars[gg_nstars].colour = (uint8_t)(~c & 0x3f);
            gg_nstars++;
        }
        const uint16_t bit = (uint16_t)((l ^ (l >> 3) ^ (l >> 5) ^ (l >> 10)) & 1);
        l = (uint16_t)((l >> 1) | (bit << 15));
    }
}
static inline uint16_t star_step(uint32_t pos, uint32_t n) { return (uint16_t)((pos + n) % STAR_LAP); }

// ---- the latches -------------------------------------------------------------------------
static GG_HOT void misc_out(int bit, int state) {
    switch (bit) {
    case 0:                                         // irq1_clear_w
        main_irq_mask = state;
        if (!state) sched_set_input(L_MAIN_IRQ, SCHED_CLEAR_LINE);
        break;
    case 1:                                         // irq2_clear_w
        sub_irq_mask = state;
        if (!state) sched_set_input(L_SUB_IRQ, SCHED_CLEAR_LINE);
        break;
    case 2:                                         // nmion_w
        sub2_nmi_mask = !state;
        break;
    case 3:                                         // RESET of sub, sub2, 51XX and 54XX (inverted)
        sched_set_input(L_SUB_RESET, state ? SCHED_CLEAR_LINE : SCHED_ASSERT_LINE);
        sched_set_input(L_SUB2_RESET, state ? SCHED_CLEAR_LINE : SCHED_ASSERT_LINE);
        sched_set_input(L_51_RESET, state ? SCHED_CLEAR_LINE : SCHED_ASSERT_LINE);
        sched_set_input(L_54_RESET, state ? SCHED_CLEAR_LINE : SCHED_ASSERT_LINE);
        break;
    default:
        break;
    }
}
static GG_HOT void misc_write(int bit, int d) {
    if (((misc_q >> bit) & 1) == d) return;
    misc_q = (uint8_t)((misc_q & ~(1u << bit)) | ((unsigned)d << bit));
    misc_out(bit, d);
}
static GG_HOT void video_write(int bit, int d) {
    if (((video_q >> bit) & 1) == d) return;
    video_q = (uint8_t)((video_q & ~(1u << bit)) | ((unsigned)d << bit));
    // Q7 is flip_screen_set; Q0-Q5 are read at VBLANK's end
}

// ---- the 06XX (namco06.cpp) --------------------------------------------------------------
static GG_HOT void n06_set_nmi(int state) {
    if (!sched_suspended(D_MAIN, SCHED_SUSPEND_HALT | SCHED_SUSPEND_RESET | SCHED_SUSPEND_DISABLE))
        sched_set_input(L_MAIN_NMI, state ? SCHED_ASSERT_LINE : SCHED_CLEAR_LINE);
}
static GG_HOT void cb_51_rw(int param) { n51_rw = (uint8_t)param; }
static GG_HOT void cb_54_cmd(int param) { n54_cmd = (uint8_t)param; }
static GG_HOT void n06_nmi_generate(int param) {
    (void)param;
    n06_timer_state = !n06_timer_state;
    if (n06_timer_state) sched_synchronize(cb_51_rw, (n06_control >> 4) & 1);   // rw[0]: the 51XX
    if (n06_timer_state && !n06_read_stretch) n06_set_nmi(SCHED_ASSERT_LINE);
    else n06_set_nmi(SCHED_CLEAR_LINE);
    n06_read_stretch = false;
    sched_set_input(L_51_IRQ, ((n06_control & 1) && n06_timer_state) ? SCHED_ASSERT_LINE : SCHED_CLEAR_LINE);
    sched_set_input(L_54_IRQ, ((n06_control & 8) && n06_timer_state) ? SCHED_ASSERT_LINE : SCHED_CLEAR_LINE);
}
static GG_HOT uint8_t n06_data_r(void) {
    if (!(n06_control & 0x10)) return 0;            // a read in write mode
    uint8_t r = 0xff;
    if (n06_control & 1) r &= n51_portO;            // the 51XX's read()
    // channels 1 and 2 have nothing on them; channel 3 (the 54XX) has no read: 0xff
    return r;
}
static GG_HOT void cb_n06_write(int param) {
    if (n06_control & 0x10) return;                 // a write in read mode
    if (n06_control & 1) sched_synchronize(cb_51_portO, param);   // the 51XX's write()
    if (n06_control & 8) sched_synchronize(cb_54_cmd, param);     // the 54XX's write()
}
static GG_HOT void cb_n06_ctrl(int param) {
    n06_control = (uint8_t)param;
    if ((n06_control & 0xe0) == 0) {
        sched_timer_adjust(tm_n06, SCHED_NEVER, 0, SCHED_NEVER);
        n06_timer_state = false;
        n06_set_nmi(SCHED_CLEAR_LINE);
        sched_set_input(L_51_IRQ, SCHED_CLEAR_LINE);
        sched_set_input(L_54_IRQ, SCHED_CLEAR_LINE);
        return;
    }
    if (n06_control & 0x10) {
        n06_set_nmi(SCHED_CLEAR_LINE);
        n06_read_stretch = true;
    } else {
        n06_read_stretch = false;
    }
    const uint32_t divisor = 1u << ((n06_control & 0xe0) >> 5);
    const uint32_t hz = 48000u / divisor;
    const sched_time_t period = (SCHED_SEC / hz) / 2;
    // to the next falling edge: attotime::from_ticks(ticks + 1, 48 kHz) - now
    const sched_time_t now = sched_now();
    const uint64_t k = sched_ticks(now, 48000u) + 1;
    const int64_t secs = (int64_t)(k / 48000u) - (int64_t)sched_epoch();
    const sched_time_t at = secs * SCHED_SEC + (sched_time_t)(k % 48000u) * (SCHED_SEC / 48000);
    sched_time_t delay = at - now;
    if (delay < 0) delay = 0;
    sched_timer_adjust(tm_n06, delay, 0, period);
}

// ---- the bus ------------------------------------------------------------------------------
static GG_HOT uint8_t gg_rd(int cpu, uint16_t a) {
    (void)cpu;
    if (a >= 0x6800 && a <= 0x6807) {
        const int n = a & 7;
        return (uint8_t)(((gg_dswb >> n) & 1) | (((gg_dswa >> n) & 1) << 1));
    }
    if (a >= 0x7000 && a <= 0x70ff) return n06_data_r();
    if (a == 0x7100) return n06_control;
    return 0;
}

static GG_HOT void gg_wr(int cpu, uint16_t a, uint8_t d) {
    if (a >= 0x6800 && a <= 0x681f) {
        if (gg_tap_hook && cpu == 2) tap("wsg", a, d);
        if (ggsnd_wsg.regs[a & 0x1f] == (d & 0x0f)) return;   // (wsg_write would do nothing: no time needed)
        const sched_time_t now = sched_now();
        wsg_write(&ggsnd_wsg, now == 0 && sched_epoch() == 0 ? WSG_TIME_ZERO : sched_ticks(now, ggsnd_wsg.rate), a & 0x1f, d);
        return;
    }
    if (a >= 0x6820 && a <= 0x6827) {
        misc_write(a & 7, d & 1);
        return;
    }
    if (a == 0x6830) {
        wd_counter = 8;                             // watchdog reset_w
        return;
    }
    if (a >= 0x7000 && a <= 0x70ff) {
        if (gg_tap_hook && cpu == 0) tap("n06", a, d);
        sched_synchronize(cb_n06_write, d);
        return;
    }
    if (a == 0x7100) {
        if (gg_tap_hook && cpu == 0) tap("n06", a, d);
        sched_synchronize(cb_n06_ctrl, d);
        return;
    }
    if (a >= 0xa000 && a <= 0xa007) {
        video_write(a & 7, d & 1);
        return;
    }
}

// ---- the timers --------------------------------------------------------------------------
static GG_HOT void tm_snd_cb(int param) {
    (void)param;
    wsg_update(&ggsnd_wsg, sched_ticks(sched_now(), ggsnd_wsg.rate));
}

static GG_HOT void tm_scan0_cb(int param) {
    (void)param;
    sched_timer_adjust(tm_scan0, time_until_pos(0), 0, SCHED_NEVER);   // reset_partial_updates
}

// VBLANK starts: the frame is drawn (MAME's frame_update, where frame_done
// runs), then the VBLANK callbacks
static GG_HOT void tm_vb_begin_cb(int param) {
    (void)param;
    vblank_start_time = sched_now();
    // the picture: screen_update_galaga's state
    memcpy(pic.vram, vram, sizeof vram);
    memcpy(pic.spr[0], ram1 + 0x380, 0x80);
    memcpy(pic.spr[1], ram2 + 0x380, 0x80);
    memcpy(pic.spr[2], ram3 + 0x380, 0x80);
    pic.flip = (video_q >> 7) & 1;
    if (pic.flip) gg_stats.flip_frames++;
    pic.star_on = star_on;
    pic.star_a = star_a;
    pic.star_b = star_b;
    if (star_on) {                                  // draw_starfield runs the LFSR through the frame
        star_pos = star_step(star_pos, star_pre);
        pic.star_p0 = star_pos;
        star_pos = star_step(star_pos, STAR_VIS + star_post);
    }
    gg_frames++;
    if (gg_vblank_hook) gg_vblank_hook(&pic);
    // the screen's VBLANK callbacks: the watchdog's
    if (--wd_counter == 0) {
        gg_stats.watchdog++;                        // MAME would soft-reset here
        wd_counter = 8;
    }
    // screen_vblank(1): vblank_irq, then the 51XX's vblank (TC low)
    if (main_irq_mask) sched_set_input(L_MAIN_IRQ, SCHED_ASSERT_LINE);
    if (sub_irq_mask) sched_set_input(L_SUB_IRQ, SCHED_ASSERT_LINE);
    sched_set_input(L_51_TC, SCHED_CLEAR_LINE);
    sched_timer_adjust(tm_vb_begin, time_until_pos(224), 0, SCHED_NEVER);
    sched_timer_adjust(tm_vb_end, VBLANK_ATTOS, 0, SCHED_NEVER);
}

static GG_HOT void tm_vb_end_cb(int param) {
    (void)param;
    // screen_vblank_galaga(0): the starfield's speed, sets and enable
    static const int8_t speed_x[8] = {0, 1, 2, 3, -4, -3, -2, -1};
    star_pre = (uint16_t)(22 * 256 + speed_x[video_q & 7]);
    star_post = 10 * 256;
    star_a = (video_q >> 3) & 1;
    star_b = (uint8_t)(((video_q >> 4) & 1) | 2);
    const uint8_t on = (video_q >> 5) & 1;
    if (!on) star_pos = 0;
    star_on = on;
    // the 51XX's vblank(0): TC high
    sched_set_input(L_51_TC, SCHED_ASSERT_LINE);
}

static GG_HOT void tm_cpu3_cb(int scanline) {
    if (sub2_nmi_mask) {                            // pulse_input_line(NMI, zero)
        sched_set_input(L_SUB2_NMI, SCHED_ASSERT_LINE);
        sched_set_input(L_SUB2_NMI, SCHED_CLEAR_LINE);
    }
    scanline += 128;
    if (scanline >= 272) scanline = 64;
    sched_timer_adjust(tm_cpu3, time_until_pos(scanline), scanline, SCHED_NEVER);
}

// ---- power on ----------------------------------------------------------------------------
void gg_init(void) {
    idle_init();
    // init_galaga: the flipped characters' bytes swapped to decode with the rest
    static bool swapped;
    if (!swapped) {
        for (int i = 0; i < 0x1000; i++)
            if ((i & 0x0808) == 0x0800) {
                const uint8_t t = gg_rom.gfx1[i];
                gg_rom.gfx1[i] = gg_rom.gfx1[i + 8];
                gg_rom.gfx1[i + 8] = t;
            }
        swapped = true;
    }
    stars_init();
    memset(vram, 0, sizeof vram);
    memset(ram1, 0, sizeof ram1);
    memset(ram2, 0, sizeof ram2);
    memset(ram3, 0, sizeof ram3);
    gg_frames = 0;
    memset(&gg_stats, 0, sizeof gg_stats);

    // the Z80s' maps: ROM 0000-3fff (sub and sub2 have 4K, the rest 0), RAM, the rest by handler
    for (int c = 0; c < 3; c++) {
        const uint8_t *rom = c == 0 ? gg_rom.main : c == 1 ? gg_rom.sub : gg_rom.sub2;
        const int rom_pages = c == 0 ? 0x40 : 0x10;
        for (int p = 0; p < 256; p++) {
            gz80_rd_page[c][p] = zero_page;
            gz80_wr_page[c][p] = sink_page;
        }
        for (int p = 0; p < rom_pages; p++) gz80_rd_page[c][p] = rom + (p << 8);
        gz80_rd_page[c][0x68] = NULL;
        gz80_wr_page[c][0x68] = NULL;
        gz80_rd_page[c][0x70] = gz80_rd_page[c][0x71] = NULL;
        gz80_wr_page[c][0x70] = gz80_wr_page[c][0x71] = NULL;
        gz80_wr_page[c][0xa0] = NULL;
        for (int p = 0; p < 8; p++) gz80_rd_page[c][0x80 + p] = gz80_wr_page[c][0x80 + p] = vram + (p << 8);
        for (int p = 0; p < 4; p++) {
            gz80_rd_page[c][0x88 + p] = gz80_wr_page[c][0x88 + p] = ram1 + (p << 8);
            gz80_rd_page[c][0x90 + p] = gz80_wr_page[c][0x90 + p] = ram2 + (p << 8);
            gz80_rd_page[c][0x98 + p] = gz80_wr_page[c][0x98 + p] = ram3 + (p << 8);
        }
        gz80_start(c);
    }
    m51.user = m54.user = NULL;
    mb88_init(&m51);
    mb88_init(&m54);
    ggsnd_init(gg_rom.snd);

    // the scheduler, the CPUs in MAME's order (the MB88s: 1.536 MHz, 6 clocks a cycle)
    sched_init();
    sched_cpu(D_MAIN, GG_MAIN_HZ, 1, 1);
    sched_cpu(D_SUB, GG_MAIN_HZ, 1, 1);
    sched_cpu(D_SUB2, GG_MAIN_HZ, 1, 1);
    sched_cpu(D_51, 1536000, 6, 1);
    sched_cpu(D_54, 1536000, 6, 1);
    sched_max_quantum(SCHED_HZ(6000));
    sched_line(L_MAIN_IRQ, D_MAIN, SCHED_LINE_NORMAL, 0xff, set_main_irq);
    sched_line(L_MAIN_NMI, D_MAIN, SCHED_LINE_NORMAL, 0xff, set_main_nmi);
    sched_line(L_SUB_IRQ, D_SUB, SCHED_LINE_NORMAL, 0xff, set_sub_irq);
    sched_line(L_SUB_RESET, D_SUB, SCHED_LINE_RESET, 0, NULL);
    sched_line(L_SUB2_RESET, D_SUB2, SCHED_LINE_RESET, 0, NULL);
    sched_line(L_SUB2_NMI, D_SUB2, SCHED_LINE_NORMAL, 0xff, set_sub2_nmi);
    sched_line(L_51_RESET, D_51, SCHED_LINE_RESET, 0, NULL);
    sched_line(L_51_IRQ, D_51, SCHED_LINE_NORMAL, 0, set_51_irq);
    sched_line(L_51_TC, D_51, SCHED_LINE_NORMAL, 0, set_51_tc);
    sched_line(L_54_RESET, D_54, SCHED_LINE_RESET, 0, NULL);
    sched_line(L_54_IRQ, D_54, SCHED_LINE_NORMAL, 0, set_54_irq);

    // the timers, in the order MAME sets them: the sound manager's, then the screen's
    tm_snd = sched_timer_alloc(tm_snd_cb);
    sched_timer_adjust(tm_snd, SCHED_HZ(50), 0, SCHED_HZ(50));
    tm_vb_begin = sched_timer_alloc(tm_vb_begin_cb);
    tm_vb_end = sched_timer_alloc(tm_vb_end_cb);
    tm_scan0 = sched_timer_alloc(tm_scan0_cb);
    tm_n06 = sched_timer_alloc(n06_nmi_generate);
    tm_ser[0] = sched_timer_alloc(tm_ser_cb);
    tm_ser[1] = sched_timer_alloc(tm_ser_cb);
    tm_cpu3 = sched_timer_alloc(tm_cpu3_cb);
    vblank_start_time = 0;
    sched_keep(&vblank_start_time);
    sched_timer_adjust(tm_vb_begin, time_until_pos(224), 0, SCHED_NEVER);
    sched_timer_adjust(tm_scan0, time_until_pos(0), 0, SCHED_NEVER);

    // the machine's reset, in device order: the CPUs, the misc latch (all
    // outputs from 1 to 0: masks off, sub2's NMI on, the others held in
    // RESET), the 06XX, the video latch, the watchdog, the starfield, and
    // last the driver's machine_reset
    for (int d = 0; d < D_N; d++) {
        sched_reset_cpu(d);
        gg_cpu_reset(d);
    }
    misc_q = 0xff;
    for (int b = 0; b < 8; b++) {
        misc_q &= (uint8_t)~(1u << b);
        misc_out(b, 0);
    }
    n06_control = 0;
    n06_timer_state = n06_read_stretch = false;
    n51_portO = n51_rw = 0;
    n54_cmd = 0;
    video_q = 0;
    wd_counter = 8;
    star_on = 0;
    star_pos = 0;
    star_pre = star_post = 0;
    star_a = star_b = 0;
    sched_timer_adjust(tm_cpu3, time_until_pos(64), 64, SCHED_NEVER);
}

void gg_run_to(uint64_t cycles) { sched_run_to(cycles, GG_MAIN_HZ); }

void gg_run_frame(void) {
    const uint32_t f = gg_frames;
    while (gg_frames == f) sched_timeslice();
}

// the time now, inside the board's callbacks too (the VBLANK hook)
uint64_t gg_now(void) { return sched_ticks(sched_now(), GG_MAIN_HZ); }
uint64_t gg_time(void) { return sched_ticks(sched_base(), GG_MAIN_HZ); }

uint8_t *gg_ram(int which) { return which == 0 ? vram : which == 1 ? ram1 : which == 2 ? ram2 : ram3; }

void gg_z80_regs(int cpu, gg_z80r_t *r) {
    gz80_regs_t z;
    gz80_regs(cpu, &z);
    *r = (gg_z80r_t){z.pc, z.sp, z.af, z.bc, z.de, z.hl, z.ix, z.iy};
}

void gg_mcu_regs(int which, gg_mcur_t *r) {
    const mb88_t *m = which ? &m54 : &m51;
    *r = (gg_mcur_t){m->PC, m->PA, m->A, m->X, m->Y, m->pio, m->TH, m->TL};
}

uint64_t gg_cpu_total(int d) { return sched_total_cycles(d); }
