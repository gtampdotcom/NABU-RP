// handy.c -- the Atari Lynx as one C machine, from Handy by K. Wilkins
// (zlib, LICENSE here). Altered for Parrot Cart: Handy's classes are one
// machine of file-scope state, built as this one file (the CPU, Suzy and
// Mikey are included below), with the display drawn into a 4-bit copy of
// the LCD rather than a host bitmap, the sound kept as the channels'
// state, and no save states, debugger or ComLynx. VENDORED.md lists every
// change.
//
//
// Copyright (c) 2004 K. Wilkins
//
// This software is provided 'as-is', without any express or implied warranty.
// In no event will the authors be held liable for any damages arising from
// the use of this software.
//
// Permission is granted to anyone to use this software for any purpose,
// including commercial applications, and to alter it and redistribute it
// freely, subject to the following restrictions:
//
// 1. The origin of this software must not be misrepresented; you must not
//    claim that you wrote the original software. If you use this software
//    in a product, an acknowledgment in the product documentation would be
//    appreciated but is not required.
//
// 2. Altered source versions must be plainly marked as such, and must not
//    be misrepresented as being the original software.
//
// 3. This notice may not be removed or altered from any source distribution.
//
#include <string.h>
#include "handy.h"
#include "handy_types.h"
#include "lynxdef.h"

#if (defined(PICO_ON_DEVICE) && PICO_ON_DEVICE) || defined(__arm__)         // NABU-RP: the board's build too.
#define HANDY_HOT __attribute__((section(".time_critical.handy")))
#define HANDY_FAR __attribute__((section(".psram.handy")))         // NABU-RP: the LCD's copies, out of SRAM.
#else
#define HANDY_HOT
#define HANDY_FAR
#endif

lynx_counts_t lynx_counts;

// ---- the system's globals (Handy's system.h) ---------------------------------------
static ULONG sys_cycle_count;
#define gSystemCycleCount sys_cycle_count
static ULONG gLastRunCycleCount;
static ULONG sys_next_timer_event;
#define gNextTimerEvent sys_next_timer_event
static ULONG gCPUWakeupTime;
static ULONG gIRQEntryCycle;
static ULONG gCPUBootAddress;
static ULONG sys_irq;
#define gSystemIRQ sys_irq
static ULONG gSystemNMI;
static ULONG sys_cpu_sleep;
#define gSystemCPUSleep sys_cpu_sleep
static ULONG gSystemCPUSleep_Saved;
static ULONG gSystemHalt;
static ULONG gThrottleNextCycleCheckpoint;
static ULONG gAudioLastUpdateCycle;
// Handy runs Mikey's four audio timers only with its audio on. Off, they
// don't put events in the CPU's way (at a high pitch they can be a thousand
// a frame): the plugin plays the channels from their registers instead
// (lynx_sound()), and no game's logic waits on an audio timer.
static ULONG gAudioEnabled = 0;

#define SCREEN_WIDTH 160
#define SCREEN_HEIGHT 102
#define HANDY_SCREEN_WIDTH 160
#define HANDY_SCREEN_HEIGHT 102

// ---- RAM, the boot ROM and the memory map ----------------------------------------
#define RAM_SIZE 65536
#define DEFAULT_RAM_CONTENTS 0xff
#define ROM_SIZE 0x200
#define ROM_CRC32 0x0D973C9Du
#define ROM_ADDR_MASK 0x01ff
#define BROM_START 0xfe00
#define BROM_SIZE 0x200
#define VECTOR_START 0xfffa
#define VECTOR_SIZE 0x6
#define NMI_VECTOR 0xfffa
#define BOOT_VECTOR 0xfffc
#define IRQ_VECTOR 0xfffe

static UBYTE lynx_ram[RAM_SIZE] __attribute__((aligned(4)));
#define mRamPointer lynx_ram
#define mpRamPointer lynx_ram
static UBYTE rom_data[ROM_SIZE];
static int mSusieEnabled, mMikieEnabled, mRomEnabled, mVectorsEnabled;

// ---- the cart (Handy's cart.cpp) ----------------------------------------------------
#define DEFAULT_CART_CONTENTS 0xFF
#define CART_NO_ROTATE 0
#define CART_ROTATE_LEFT 1
#define CART_ROTATE_RIGHT 2
static UBYTE *cart_mCartBank0, *cart_mCartBank1, *cart_mCartBank0A, *cart_mCartBank1A;
static ULONG cart_mMaskBank0, cart_mMaskBank1;
static ULONG cart_mShiftCount0, cart_mShiftCount1;
static ULONG cart_mCountMask0, cart_mCountMask1;
static ULONG cart_mCounter, cart_mShifter, cart_mAddrData, cart_mStrobe, cart_last_strobe;
static bool cart_mWriteEnableBank0, cart_mWriteEnableBank1, cart_mAudinFlag;
static int cart_rotation;
static char cart_name[33];

static void cart_Reset(void) {
    cart_mCounter = 0;
    cart_mShifter = 0;
    cart_mAddrData = 0;
    cart_mStrobe = 0;
    cart_last_strobe = 0;
}
static bool cart_GetAudin(void) { return cart_mAudinFlag; }
static ULONG cart_GetCounterValue(void) { return cart_mCounter; }
static void cart_CartAddressStrobe(bool strobe) {
    cart_mStrobe = strobe;
    if (cart_mStrobe) cart_mCounter = 0;
    if (cart_mStrobe && !cart_last_strobe) {
        // Clock a bit into the shifter
        cart_mShifter = cart_mShifter << 1;
        cart_mShifter += cart_mAddrData ? 1 : 0;
        cart_mShifter &= 0xff;
    }
    cart_last_strobe = cart_mStrobe;
}
static void cart_CartAddressData(bool data) { cart_mAddrData = data; }
#define CART_STEP() do { if (!cart_mStrobe) { cart_mCounter++; cart_mCounter &= 0x07ff; } } while (0)
static void cart_Poke0(UBYTE data) {
    if (cart_mWriteEnableBank0) cart_mCartBank0[((cart_mShifter << cart_mShiftCount0) + (cart_mCounter & cart_mCountMask0)) & cart_mMaskBank0] = data;
    CART_STEP();
}
static void cart_Poke0A(UBYTE data) {
    if (cart_mWriteEnableBank0) cart_mCartBank0A[((cart_mShifter << cart_mShiftCount0) + (cart_mCounter & cart_mCountMask0)) & cart_mMaskBank0] = data;
    CART_STEP();
}
static void cart_Poke1(UBYTE data) {
    if (cart_mWriteEnableBank1) cart_mCartBank1[((cart_mShifter << cart_mShiftCount1) + (cart_mCounter & cart_mCountMask1)) & cart_mMaskBank1] = data;
    CART_STEP();
}
static void cart_Poke1A(UBYTE data) {
    if (cart_mWriteEnableBank1) cart_mCartBank1A[((cart_mShifter << cart_mShiftCount1) + (cart_mCounter & cart_mCountMask1)) & cart_mMaskBank1] = data;
    CART_STEP();
}
static UBYTE cart_Peek0(void) {
    UBYTE d = cart_mCartBank0[((cart_mShifter << cart_mShiftCount0) + (cart_mCounter & cart_mCountMask0)) & cart_mMaskBank0];
    CART_STEP();
    return d;
}
static UBYTE cart_Peek0A(void) {
    UBYTE d = cart_mCartBank0A[((cart_mShifter << cart_mShiftCount0) + (cart_mCounter & cart_mCountMask0)) & cart_mMaskBank0];
    CART_STEP();
    return d;
}
static UBYTE cart_Peek1(void) {
    UBYTE d = cart_mCartBank1[((cart_mShifter << cart_mShiftCount1) + (cart_mCounter & cart_mCountMask1)) & cart_mMaskBank1];
    CART_STEP();
    return d;
}
static UBYTE cart_Peek1A(void) {
    UBYTE d = cart_mCartBank1A[((cart_mShifter << cart_mShiftCount1) + (cart_mCounter & cart_mCountMask1)) & cart_mMaskBank1];
    CART_STEP();
    return d;
}

// ---- the EEPROM: not in this version (a few later games save to one) --------------
static bool eeprom_Available(void) { return false; }
static bool eeprom_OutputBit(void) { return false; }
static void eeprom_ProcessEepromBusy(void) {}
static void eeprom_ProcessEepromCounter(UWORD cnt) { (void)cnt; }
static void eeprom_ProcessEepromIO(UBYTE iodir, UBYTE iodat) { (void)iodir; (void)iodat; }

// ---- the parts' calls to each other -------------------------------------------------
static UBYTE system_peek(ULONG addr);
static void system_poke(ULONG addr, UBYTE data);
static void system_Reset(void);
static ULONG susie_PaintSprites(void);
static UBYTE susie_Peek(ULONG addr);
static void susie_Poke(ULONG addr, UBYTE data);
static void susie_Reset(void);
static UBYTE mikie_Peek(ULONG addr);
static void mikie_Poke(ULONG addr, UBYTE data);
static void mikie_Reset(void);
static void mikie_Update(void);
static inline bool mikie_SwitchAudInValue(void);
static void mikie_UpdateSound(void);
static void system_HLE_BIOS_FE00(void);
static void system_HLE_BIOS_FE19(void);
static void system_HLE_BIOS_FE4A(void);
static void system_HLE_BIOS_FF80(void);

// ---- the 65C02 (Handy's c65c02.h) --------------------------------------------------
typedef struct {
    int PS, A, X, Y, SP, Opcode, Operand, PC;
    bool NMI, IRQ, WAIT;
} C6502_REGS;

// The registers between runs. While the CPU runs (cpu_exec()) they and the
// clock are its locals, which the compiler keeps in registers, and go back
// here before anything outside the CPU runs (Mikey, Suzy, the ROM).
static int cpu_A, cpu_X, cpu_Y, cpu_SP, cpu_Opcode, cpu_Operand, cpu_PC;
static int cpu_N, cpu_V, cpu_B, cpu_D, cpu_I, cpu_Z, cpu_C;
static int mIRQActive;
static uint32_t cpu_resets;     // cpu_Reset()s: a running CPU takes its registers again
#define mA cpu_A
#define mX cpu_X
#define mY cpu_Y
#define mSP cpu_SP
#define mOpcode cpu_Opcode
#define mOperand cpu_Operand
#define mPC cpu_PC
#define mN cpu_N
#define mV cpu_V
#define mB cpu_B
#define mD cpu_D
#define mI cpu_I
#define mZ cpu_Z
#define mC cpu_C

#define CPU_PEEK(m) ((((ULONG)(m)) < 0xfc00) ? lynx_ram[(m)] : system_peek(m))
#define CPU_PEEKW(m) ((((ULONG)(m)) < 0xfc00) ? (lynx_ram[(m)] + (lynx_ram[(m) + 1] << 8)) : (system_peek(m) + (system_peek((m) + 1) << 8)))
#define CPU_POKE(m1, m2) { if (((ULONG)(m1)) < 0xfc00) lynx_ram[(m1)] = (UBYTE)(m2); else system_poke((m1), (UBYTE)(m2)); }

static inline int cpu_ps_get(void) {
    UBYTE ps = 0x20;
    if (mN) ps |= 0x80;
    if (mV) ps |= 0x40;
    if (mB) ps |= 0x10;
    if (mD) ps |= 0x08;
    if (mI) ps |= 0x04;
    if (mZ) ps |= 0x02;
    if (mC) ps |= 0x01;
    return ps;
}
static int cpu_GetPC(void) { return mPC; }
static void xILLEGAL(void) {}

#include "c6502mak.h"

static void cpu_Reset(void) {
    mA = 0;
    mX = 0;
    mY = 0;
    mSP = 0xff;
    mOpcode = 0;
    mOperand = 0;
    mPC = CPU_PEEKW(BOOT_VECTOR);
    mN = FALSE;
    mV = FALSE;
    mB = FALSE;
    mD = FALSE;
    mI = TRUE;
    mZ = TRUE;
    mC = FALSE;
    mIRQActive = FALSE;
    gSystemNMI = FALSE;
    gSystemIRQ = FALSE;
    gSystemCPUSleep = FALSE;
    gSystemCPUSleep_Saved = FALSE;
    cpu_resets++;
}

// Handy's run loop (CSystem::Update) and its C65C02::Update, one
// instruction at a time, until the clock reaches the checkpoint
static HANDY_HOT void cpu_exec(void) {
    int lA = cpu_A, lX = cpu_X, lY = cpu_Y, lSP = cpu_SP, lPC = cpu_PC;
    int lN = cpu_N, lV = cpu_V, lB = cpu_B, lD = cpu_D, lI = cpu_I, lZ = cpu_Z, lC = cpu_C;
    // the clock, the run's end and Mikey's next event; the IRQ line and the
    // CPU's sleep (only Mikey's calls, the IRQ's entry and a few opcodes
    // change these)
    ULONG lcyc = sys_cycle_count, target = gThrottleNextCycleCheckpoint, lnext = sys_next_timer_event;
    ULONG lirq = sys_irq, lsleep = sys_cpu_sleep;
    uint32_t resets = cpu_resets;
    // a run of instructions with nothing to check between them, to the
    // clock's lend (CPU_IN() ends it: lend = lcyc)
    ULONG lend = 0;
#define CPU_OUT() (sys_cycle_count = lcyc, sys_irq = lirq, sys_cpu_sleep = lsleep, cpu_A = lA, cpu_X = lX, cpu_Y = lY, \
                   cpu_SP = lSP, cpu_PC = lPC, cpu_N = lN, cpu_V = lV, cpu_B = lB, cpu_D = lD, cpu_I = lI, cpu_Z = lZ, \
                   cpu_C = lC)
#define CPU_IN() do { \
        lcyc = sys_cycle_count; \
        lend = lcyc; \
        target = gThrottleNextCycleCheckpoint; \
        lnext = sys_next_timer_event; \
        lirq = sys_irq; \
        lsleep = sys_cpu_sleep; \
        if (cpu_resets != resets) { \
            resets = cpu_resets; \
            lA = cpu_A, lX = cpu_X, lY = cpu_Y, lSP = cpu_SP, lPC = cpu_PC; \
            lN = cpu_N, lV = cpu_V, lB = cpu_B, lD = cpu_D, lI = cpu_I, lZ = cpu_Z, lC = cpu_C; \
        } \
    } while (0)
#undef mA
#undef mX
#undef mY
#undef mSP
#undef mOpcode
#undef mOperand
#undef mPC
#undef mN
#undef mV
#undef mB
#undef mD
#undef mI
#undef mZ
#undef mC
#undef gSystemCycleCount
#undef gNextTimerEvent
#undef gSystemIRQ
#undef gSystemCPUSleep
#undef CPU_PEEK
#undef CPU_PEEKW
#undef CPU_POKE
#define mA lA
#define mX lX
#define mY lY
#define mSP lSP
#define mOpcode lOpcode
#define mOperand lOperand
#define mPC lPC
#define mN lN
#define mV lV
#define mB lB
#define mD lD
#define mI lI
#define mZ lZ
#define mC lC
#define gSystemCycleCount lcyc
#define gNextTimerEvent lnext
#define gSystemIRQ lirq
#define gSystemCPUSleep lsleep
#define CPU_IO_PEEK(m) __extension__({ ULONG a_ = (m); CPU_OUT(); UBYTE v_ = system_peek(a_); CPU_IN(); v_; })
#define CPU_PEEK(m) ((((ULONG)(m)) < 0xfc00) ? lynx_ram[(m)] : CPU_IO_PEEK(m))
#define CPU_PEEKW(m) ((((ULONG)(m)) < 0xfc00) ? (lynx_ram[(m)] + (lynx_ram[(m) + 1] << 8)) : (CPU_IO_PEEK(m) + (CPU_IO_PEEK((m) + 1) << 8)))
#define CPU_POKE(m1, m2) { ULONG a_ = (m1); UBYTE d_ = (UBYTE)(m2); if (a_ < 0xfc00) lynx_ram[a_] = d_; else { CPU_OUT(); system_poke(a_, d_); CPU_IN(); } }
#define CPU_RUN_END() (lend = lcyc)
#define cpu_ps_get() ((mN ? 0x80 : 0) | (mV ? 0x40 : 0) | 0x20 | (mB ? 0x10 : 0) | (mD ? 0x08 : 0) | (mI ? 0x04 : 0) | (mZ ? 0x02 : 0) | (mC ? 0x01 : 0))
#define cpu_ps_set(ps) do { int ps_ = (ps); mN = ps_ & 0x80; mV = ps_ & 0x40; mB = ps_ & 0x10; mD = ps_ & 0x08; mI = ps_ & 0x04; mZ = ps_ & 0x02; mC = ps_ & 0x01; } while (0)
    while ((int32_t)(lcyc - target) < 0) {
        // Only update if there is a predicted timer event
        if (lcyc >= gNextTimerEvent) {
            CPU_OUT();
            mikie_Update();
            CPU_IN();
        }
        // Step the processor through 1 instruction (C65C02::Update)
        if (gSystemIRQ && !mI) {
            // IRQ signal clearance is handled by mikie_Update() as this
            // is the only source of interrupts
            PUSH(mPC >> 8);
            PUSH(mPC & 0xff);
            PUSH(cpu_ps_get() & 0xef);  // Clear B flag on stack
            mI = TRUE;                  // Stop further interrupts
            mD = FALSE;                 // Clear decimal mode
            mPC = CPU_PEEKW(IRQ_VECTOR);
            // Save the sleep state as an irq has possibly woken the processor
            gSystemCPUSleep_Saved = gSystemCPUSleep;
            gSystemCPUSleep = FALSE;
            gIRQEntryCycle = gSystemCycleCount;
            gSystemIRQ = FALSE;
        }
        if (!gSystemCPUSleep) {
            // Parrot Cart: this instruction, then more while nothing
            // Handy checks between them can happen: the clock short of
            // the run's end and of Mikey's next event (lend: the nearer),
            // no IRQ waiting and the CPU awake. Only a read or write
            // outside RAM or Mikey's update changes those, and their
            // CPU_IN() ends the run (lend = lcyc). (Both are less than
            // 2^31 ahead: the run's end is, and lend is the nearer.)
            lend = lcyc;
            if (!gSystemIRQ && (int32_t)(lcyc - target) < 0 && lcyc < gNextTimerEvent) {
                const ULONG d1 = target - lcyc, d2 = gNextTimerEvent - lcyc;
                lend += d1 < d2 ? d1 : d2;
            }
            do {
                unsigned lOpcode;
                int lOperand;
#ifdef HANDY_COUNTS
                lynx_counts.instructions++;
#endif
                mOpcode = CPU_PEEK(mPC);
                mPC++;
#include "cpu_ops.inc"
            op_end:;
            } while ((int32_t)(lcyc - lend) < 0);
        }
        // If the CPU is asleep then skip to the next timer event
        if (gSystemCPUSleep) gSystemCycleCount = gNextTimerEvent;
    }
    CPU_OUT();
#undef CPU_RUN_END
#undef cpu_ps_get
#undef cpu_ps_set
#undef CPU_PEEK
#undef CPU_PEEKW
#undef CPU_POKE
#undef gSystemCycleCount
#undef gNextTimerEvent
#undef gSystemIRQ
#undef gSystemCPUSleep
#undef mA
#undef mX
#undef mY
#undef mSP
#undef mOpcode
#undef mOperand
#undef mPC
#undef mN
#undef mV
#undef mB
#undef mD
#undef mI
#undef mZ
#undef mC
#define gSystemCycleCount sys_cycle_count
#define gNextTimerEvent sys_next_timer_event
#define gSystemIRQ sys_irq
#define gSystemCPUSleep sys_cpu_sleep
}

// ---- Suzy and Mikey ----------------------------------------------------------------
#define RAM_PEEK(m) (lynx_ram[(m)])
#define RAM_PEEKW(m) (lynx_ram[(m)] + (lynx_ram[(m) + 1] << 8))
#define RAM_POKE(m1, m2) { lynx_ram[(m1)] = (m2); }
#include "susie.inc"

// the LCD as the line DMA read it: two pictures, one being drawn
static UBYTE lcd[2][LYNX_H * 80] __attribute__((aligned(4))) HANDY_FAR;
static uint16_t lcd_pal[2][LYNX_H][16] __attribute__((aligned(4))) HANDY_FAR;
static int lcd_draw;            // the one the DMA is filling
static uint32_t lcd_frames;
static int lcd_new = 1;         // a picture since lynx_picture_mark() not the same as the one before it
// the palette's writes so far, and for each picture the lines with a write
// between them and the line above (lynx_palette_new())
static uint32_t pal_writes;
static uint32_t lcd_pal_w;          // the writes at the latest line of the one being drawn with a new one
static int lcd_lines;               // its lines so far, from line 0 (-1: none yet)
static bool lcd_pal_odd;            // flipped or not flipped since its line 0
static uint32_t lcd_pal_new[2][4];  // bit y: a write between line y-1 and line y
static bool lcd_pal_known[2];       // all 102 lines drawn, the same way up: lcd_pal_new[] says

// the picture just drawn (lines and colours) not the same as the one before
static int lcd_differs(void) {
    const uint32_t *a = (const uint32_t *)(const void *)lcd[0], *b = (const uint32_t *)(const void *)lcd[1];
    for (size_t i = 0; i < sizeof lcd[0] / 4; i++)
        if (a[i] != b[i]) return 1;
    a = (const uint32_t *)(const void *)lcd_pal[0];
    b = (const uint32_t *)(const void *)lcd_pal[1];
    for (size_t i = 0; i < sizeof lcd_pal[0] / 4; i++)
        if (a[i] != b[i]) return 1;
    return 0;
}

// The clock without its wraps (mikie_Update() takes 0x80000000 off it now
// and then), for lynx_clock(); and the DAC's level for samples a game writes
// itself (lynx_dac_on(), mikie_UpdateSound()). lynx_dac() is the plugin's,
// a leaf: it doesn't call back into this file, so the CPU, which may write
// the audio registers, keeps what it holds in registers across the call
// (with a pointer to a function it was 22 KB bigger).
static uint32_t sys_wraps;
static bool dac_on;
static int dac_level;
void lynx_dac(uint64_t clock, int level) __attribute__((leaf));
uint64_t lynx_clock(void) { return (uint64_t)sys_wraps * 0x80000000u + sys_cycle_count; }
void lynx_dac_on(bool on) { dac_on = on; }

#include "mikie.inc"

// ---- the sound: each channel's tone, for the plugin's own sound chip ---------------
static void voice_state(int x, ULONG enable, ULONG reload, ULONG done, ULONG linking, ULONG bkup,
                        int8_t volume, ULONG shaper, uint32_t prev_hz_x16, lynx_voice_t *v) {
    memset(v, 0, sizeof *v);
    v->out = mAUDIO_OUTPUT[x];
    if (!enable || (!reload && done)) return;
    // underflows a second, in 1/16 Hz: the 1 MHz clock >> linking, or the
    // timer before it in the chain (linking 7)
    uint64_t rate_x16 = linking == 7 ? prev_hz_x16 : ((16000000ull >> linking) / (bkup + 1));
    if (linking == 7) rate_x16 = rate_x16 / (bkup + 1);
    // the LFSR: a tone when its state comes round again within 64 clocks
    ULONG s = shaper;
    for (int i = 0; i < 12; i++) s = mikie_GetLfsrNext(s);
    ULONG s0 = s;
    int period = 0;
    for (int i = 1; i <= 64; i++) {
        s = mikie_GetLfsrNext(s);
        if (s == s0) { period = i; break; }
    }
    int lvl = volume < 0 ? -volume : volume;
    if (lvl > 127) lvl = 127;
    // the stereo attenuation, as Handy's mixer: left and right averaged
    int l = (mSTEREO & (0x10 << x)) ? 0 : (mPAN & (0x10 << x)) ? lvl * ((mAUDIO_ATTEN[x] >> 4) & 15) / 16 : lvl;
    int r = (mSTEREO & (0x01 << x)) ? 0 : (mPAN & (0x01 << x)) ? lvl * (mAUDIO_ATTEN[x] & 15) / 16 : lvl;
    v->level = (uint8_t)((l + r) / 2);
    if (period) {
        // a pattern of 0s and 1s repeating every period clocks; one that
        // never changes is silence
        ULONG t = s0, ones = 0;
        for (int i = 0; i < period; i++) { ones += t & 1; t = mikie_GetLfsrNext(t); }
        if (ones == 0 || ones == (ULONG)period) { v->level = 0; return; }
        v->hz_x16 = (uint32_t)(rate_x16 / period);
    } else {
        v->noise = true;
        v->hz_x16 = (uint32_t)rate_x16;
    }
}

void lynx_sound(lynx_voice_t v[4]) {
    // the chain: timer 7 clocks audio 0 when its linking is 7
    uint32_t t7 = mTIM_7_ENABLE_COUNT ? (uint32_t)((16000000ull >> (mTIM_7_LINKING == 7 ? 0 : mTIM_7_LINKING)) / (mTIM_7_BKUP + 1)) : 0;
    voice_state(0, mAUDIO_0_ENABLE_COUNT, mAUDIO_0_ENABLE_RELOAD, mAUDIO_0_TIMER_DONE, mAUDIO_0_LINKING, mAUDIO_0_BKUP, mAUDIO_0_VOLUME, mAUDIO_0_WAVESHAPER, t7, &v[0]);
    uint32_t r0 = mAUDIO_0_LINKING == 7 ? 0 : (uint32_t)((16000000ull >> mAUDIO_0_LINKING) / (mAUDIO_0_BKUP + 1));
    voice_state(1, mAUDIO_1_ENABLE_COUNT, mAUDIO_1_ENABLE_RELOAD, mAUDIO_1_TIMER_DONE, mAUDIO_1_LINKING, mAUDIO_1_BKUP, mAUDIO_1_VOLUME, mAUDIO_1_WAVESHAPER, r0, &v[1]);
    uint32_t r1 = mAUDIO_1_LINKING == 7 ? r0 / (mAUDIO_1_BKUP + 1) : (uint32_t)((16000000ull >> mAUDIO_1_LINKING) / (mAUDIO_1_BKUP + 1));
    voice_state(2, mAUDIO_2_ENABLE_COUNT, mAUDIO_2_ENABLE_RELOAD, mAUDIO_2_TIMER_DONE, mAUDIO_2_LINKING, mAUDIO_2_BKUP, mAUDIO_2_VOLUME, mAUDIO_2_WAVESHAPER, r1, &v[2]);
    uint32_t r2 = mAUDIO_2_LINKING == 7 ? r1 / (mAUDIO_2_BKUP + 1) : (uint32_t)((16000000ull >> mAUDIO_2_LINKING) / (mAUDIO_2_BKUP + 1));
    voice_state(3, mAUDIO_3_ENABLE_COUNT, mAUDIO_3_ENABLE_RELOAD, mAUDIO_3_TIMER_DONE, mAUDIO_3_LINKING, mAUDIO_3_BKUP, mAUDIO_3_VOLUME, mAUDIO_3_WAVESHAPER, r2, &v[3]);
}

// ---- the memory map (Handy's memmap.cpp, without its 64K table of handlers) ---------
static void memmap_Poke(UBYTE data) {
    mSusieEnabled = (data & 0x01) ? FALSE : TRUE;
    mMikieEnabled = (data & 0x02) ? FALSE : TRUE;
    mRomEnabled = (data & 0x04) ? FALSE : TRUE;
    mVectorsEnabled = (data & 0x08) ? FALSE : TRUE;
}
static UBYTE memmap_Peek(void) {
    UBYTE r = 0;
    r += mSusieEnabled ? 0 : 0x01;
    r += mMikieEnabled ? 0 : 0x02;
    r += mRomEnabled ? 0 : 0x04;
    r += mVectorsEnabled ? 0 : 0x08;
    return r;
}

// $FC00-$FFFF as the CPU sees it
static HANDY_HOT UBYTE system_peek(ULONG addr) {   // NABU-RP: HANDY_HOT (these four)
    addr &= 0xffff;
    if (addr < 0xfd00) return mSusieEnabled ? susie_Peek(addr) : lynx_ram[addr];
    if (addr < 0xfe00) return mMikieEnabled ? mikie_Peek(addr) : lynx_ram[addr];
    if (addr < 0xfff8) return mRomEnabled ? rom_data[addr & ROM_ADDR_MASK] : lynx_ram[addr];
    if (addr == 0xfff9) return memmap_Peek();
    if (addr >= VECTOR_START) return mVectorsEnabled ? rom_data[addr & ROM_ADDR_MASK] : lynx_ram[addr];
    return lynx_ram[addr];
}
static HANDY_HOT void system_poke(ULONG addr, UBYTE data) {
    addr &= 0xffff;
    if (addr < 0xfd00) { if (mSusieEnabled) susie_Poke(addr, data); else lynx_ram[addr] = data; return; }
    if (addr < 0xfe00) { if (mMikieEnabled) mikie_Poke(addr, data); else lynx_ram[addr] = data; return; }
    if (addr < 0xfff8) { if (!mRomEnabled) lynx_ram[addr] = data; return; }
    if (addr == 0xfff9) { memmap_Poke(data); return; }
    if (addr >= VECTOR_START) { if (!mVectorsEnabled) lynx_ram[addr] = data; return; }
    lynx_ram[addr] = data;
}

// Handy calls these for its boot without a BIOS image; this build needs the image.
static void system_HLE_BIOS_FE00(void) {}
static void system_HLE_BIOS_FE19(void) {}
static void system_HLE_BIOS_FE4A(void) {}
static void system_HLE_BIOS_FF80(void) {}

// A BLL .o file (homebrew, and some unreleased games, often named .lnx):
// a program for the Lynx's RAM, with no cart, which Handy knows by "BS93"
// at its 6th byte (CSystem's HANDY_FILETYPE_HOMEBREW). Its 10-byte header
// ($80 $08, a branch over the rest of it; the load address and the size,
// big-endian; "BS93") is loaded with the program, 10 bytes below the load
// address, the rest of RAM 0, as Handy's CRam::Reset does, and after the
// reset the CPU starts at the header, the timers and display set as the
// boot ROM would have left them (CSystem::Reset, CMikie::PresetForHomebrew).
static const uint8_t *home_data;   // the .o, kept in lynx_load()'s memory (NULL: a cart)
static uint32_t home_size;

static void home_reset(void) {
    const uint32_t load = ((uint32_t)(home_data[2] << 8 | home_data[3]) - 10) & 0xffff;
    uint32_t n = (uint32_t)(home_data[4] << 8 | home_data[5]);
    if (n > home_size) n = home_size;
    if (n > RAM_SIZE - load) n = RAM_SIZE - load;
    memset(lynx_ram, 0, load);
    memcpy(lynx_ram + load, home_data, n);
    memset(lynx_ram + load + n, 0, RAM_SIZE - load - n);
    gCPUBootAddress = load;
    mTIM_0_BKUP = 0x9e;
    mTIM_0_ENABLE_RELOAD = TRUE;
    mTIM_0_ENABLE_COUNT = TRUE;
    mTIM_2_BKUP = 0x68;
    mTIM_2_ENABLE_RELOAD = TRUE;
    mTIM_2_ENABLE_COUNT = TRUE;
    mTIM_2_LINKING = 7;
    mDISPCTL_DMAEnable = TRUE;
    mDISPCTL_Flip = FALSE;
    mDISPCTL_FourColour = 0;
    mDISPCTL_Colour = TRUE;
    cpu_PC = (int)load;
}

static void system_Reset(void) {
    gSystemCycleCount = 0;
    gLastRunCycleCount = 0;
    gNextTimerEvent = 0;
    gCPUBootAddress = 0;
    gSystemIRQ = FALSE;
    gSystemNMI = FALSE;
    gSystemCPUSleep = FALSE;
    gSystemHalt = FALSE;
    gThrottleNextCycleCheckpoint = 0;
    gAudioLastUpdateCycle = 0;
    sys_wraps = 0;
    dac_level = 0;
    memmap_Poke(0);
    cart_Reset();
    memset(lynx_ram, DEFAULT_RAM_CONTENTS, RAM_SIZE);
    mikie_Reset();
    susie_Reset();
    cpu_Reset();
    if (home_data) home_reset();
}

// ---- the API -------------------------------------------------------------------------
static uint32_t crc32_of(const uint8_t *p, uint32_t n) {
    uint32_t c = 0xffffffffu;
    for (uint32_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1)));
    }
    return ~c;
}

static int bank_shape(uint32_t page, ULONG *mask, ULONG *shift, ULONG *cmask) {
    switch (page) {
    case 0x000: *mask = 0; *shift = 0; *cmask = 0; return 0;
    case 0x100: *mask = 0x00ffff; *shift = 8; *cmask = 0x0ff; return 0;
    case 0x200: *mask = 0x01ffff; *shift = 9; *cmask = 0x1ff; return 0;
    case 0x400: *mask = 0x03ffff; *shift = 10; *cmask = 0x3ff; return 0;
    case 0x800: *mask = 0x07ffff; *shift = 11; *cmask = 0x7ff; return 0;
    }
    return -2;
}

// (a .o: cart_layout()'s home, home_reset())
typedef struct { uint32_t page0, page1, header; int rotation, audin, home; } layout_t;
static void cart_layout(const uint8_t *g, uint32_t size, layout_t *l) {
    memset(l, 0, sizeof *l);
    if (size >= 10 && g[6] == 'B' && g[7] == 'S' && g[8] == '9' && g[9] == '3') {
        // Handy's empty cart: no banks (bank 1 is RAM), nothing of the file in them
        l->home = 1;
        l->header = size;
    } else if (size >= 64 && g[0] == 'L' && g[1] == 'Y' && g[2] == 'N' && g[3] == 'X' && (g[8] | g[9] << 8) == 1) {
        l->header = 64;
        l->page0 = g[4] | g[5] << 8;
        l->page1 = g[6] | g[7] << 8;
        l->rotation = g[58];
        l->audin = g[59] & 1;
        if (l->rotation != CART_ROTATE_LEFT && l->rotation != CART_ROTATE_RIGHT) l->rotation = 0;
    } else {
        // no header: everything in bank 0, as Handy guesses (its CRC list of
        // the few carts that need more isn't here)
        l->page0 = size >> 8;
    }
}

uint32_t lynx_cart_room(const uint8_t *image, uint32_t size) {
    layout_t l;
    cart_layout(image, size, &l);
    ULONG m0, s0, c0, m1, s1, c1;
    if (bank_shape(l.page0, &m0, &s0, &c0) || bank_shape(l.page1, &m1, &s1, &c1)) return 0;
    if (!m1) m1 = 0xffff;  // an unused bank 1 is 64K of RAM
    uint32_t room = (m0 + 1) + (m1 + 1);
    if (l.audin) room += (m0 + 1) + (m1 + 1);
    if (l.home) room += size;       // the .o's copy, after the banks
    return room;
}

int lynx_load(const uint8_t *g, uint32_t size, const uint8_t *bios, uint8_t *mem, uint32_t mem_size) {
    if (crc32_of(bios, ROM_SIZE) != ROM_CRC32) return -3;
    layout_t l;
    cart_layout(g, size, &l);
    if (bank_shape(l.page0, &cart_mMaskBank0, &cart_mShiftCount0, &cart_mCountMask0)) return -2;
    if (bank_shape(l.page1, &cart_mMaskBank1, &cart_mShiftCount1, &cart_mCountMask1)) return -2;
    uint32_t room = lynx_cart_room(g, size);
    if (room > mem_size) return -1;
    memset(cart_name, 0, sizeof cart_name);
    if (l.header && !l.home) memcpy(cart_name, g + 10, 32);
    cart_rotation = l.rotation;
    cart_mAudinFlag = l.audin;
    cart_mWriteEnableBank0 = FALSE;
    cart_mWriteEnableBank1 = FALSE;
    bool bank1_ram = cart_mMaskBank1 == 0;
    uint32_t b0 = cart_mMaskBank0 + 1, b1 = bank1_ram ? 0x10000 : cart_mMaskBank1 + 1;
    if (!cart_mMaskBank0) b0 = 1;
    // the banks, laid out at the start of mem: the image may sit past them
    cart_mCartBank0 = mem;
    cart_mCartBank1 = mem + b0;
    cart_mCartBank0A = l.audin ? cart_mCartBank1 + b1 : cart_mCartBank0;
    cart_mCartBank1A = l.audin ? cart_mCartBank0A + b0 : cart_mCartBank1;
    const uint8_t *data = g + l.header;
    uint32_t left = size > l.header ? size - l.header : 0;
    uint32_t n0 = left < b0 ? left : b0;
    // the image's parts move down (memmove: they may overlap if image is in mem)
    uint32_t n1 = left - n0 < (bank1_ram ? 0 : b1) ? left - n0 : (bank1_ram ? 0 : b1);
    uint32_t na0 = 0, na1 = 0;
    if (l.audin) {
        uint32_t r = left - n0 - n1;
        na0 = r < b0 ? r : b0;
        na1 = r - na0 < b1 ? r - na0 : b1;
    }
    // copy from the end backwards when the image lies above (it always does
    // when it's in mem: the banks start at mem)
    if (l.audin) {
        memmove(cart_mCartBank1A, data + n0 + n1 + na0, na1);
        memset(cart_mCartBank1A + na1, DEFAULT_CART_CONTENTS, b1 - na1);
        memmove(cart_mCartBank0A, data + n0 + n1, na0);
        memset(cart_mCartBank0A + na0, DEFAULT_CART_CONTENTS, b0 - na0);
    }
    if (!bank1_ram) {
        memmove(cart_mCartBank1, data + n0, n1);
        memset(cart_mCartBank1 + n1, DEFAULT_CART_CONTENTS, b1 - n1);
    }
    memmove(cart_mCartBank0, data, n0);
    if (b0 > n0) memset(cart_mCartBank0 + n0, DEFAULT_CART_CONTENTS, b0 - n0);
    if (bank1_ram) {
        // Handy: an unused bank 1 is 64K of RAM the game can write
        cart_mMaskBank1 = 0x00ffff;
        cart_mShiftCount1 = 8;
        cart_mCountMask1 = 0x0ff;
        memset(cart_mCartBank1, DEFAULT_RAM_CONTENTS, b1);
        cart_mWriteEnableBank1 = TRUE;
    }
    // a .o: kept after the banks, for each reset
    home_data = NULL;
    home_size = 0;
    if (l.home) {
        uint8_t *at = cart_mCartBank1 + b1;
        memmove(at, g, size);
        home_data = at;
        home_size = size;
    }
    memcpy(rom_data, bios, ROM_SIZE);
    return 0;
}

void lynx_reset(void) {
    system_Reset();
    lcd_draw = 0;
    lcd_frames = 0;
    memset(lcd, 0, sizeof lcd);
    memset(lcd_pal, 0, sizeof lcd_pal);
    lcd_new = 1;
    pal_writes = 0;
    lcd_pal_w = 0;
    lcd_pal_odd = false;
    lcd_lines = -1;
    memset(lcd_pal_new, 0, sizeof lcd_pal_new);
    lcd_pal_known[0] = lcd_pal_known[1] = false;
}

void lynx_set_buttons(uint32_t data) {
    mJOYSTICK.Byte = (UBYTE)data;
    mSWITCHES.Byte = (UBYTE)(data >> 8);
}

HANDY_HOT void lynx_run(uint32_t ticks) {
    // runs to a target that moves on by ticks each call, so a run's overshoot
    // (the last instruction's cycles) comes off the next. The target is kept
    // in a counter mikie_Update() moves back with the clock when it wraps.
    gThrottleNextCycleCheckpoint += ticks;
    cpu_exec();
}

const char *lynx_cart_name(void) { return cart_name; }
int lynx_cart_rotation(void) { return cart_rotation; }
uint32_t lynx_frames(void) { return lcd_frames; }
void lynx_picture_mark(void) { lcd_new = 0; }
bool lynx_picture_same(void) { return !lcd_new; }
const uint8_t *lynx_picture(void) { return lcd[lcd_draw ^ 1]; }
const uint16_t (*lynx_palette(void))[16] { return (const uint16_t (*)[16])lcd_pal[lcd_draw ^ 1]; }
const uint32_t *lynx_palette_new(void) { return lcd_pal_known[lcd_draw ^ 1] ? lcd_pal_new[lcd_draw ^ 1] : NULL; }
