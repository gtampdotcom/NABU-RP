/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuNative.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - native RP2350 programs. A .rp2 on the SD card (NabuApp.h) is read, put in SRAM (the
//                  plugins' place, none being loaded) or PSRAM, relocated and called on Core 1 in place of the Z80,
//                  which is halted as for the other modes of NabuConsole.c. It gets t_NappApi: the NABU's ports, its
//                  keyboard, the SD card (Core 0 jobs), memory. Its return, or the TV/NABU key, is the end of it:
//                  back to the menu.
//
//                  The PC build (mame/picoz80native.c) cannot run Arm code: a program it has built in by the name in
//                  the header runs instead, as a fiber that idle() switches out of for a scan line at a time.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#include "Z80CPU.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <stdlib.h>
#include <stdint.h>
#include <pico/stdlib.h>

#include "hardware/sync.h"
#include "hardware/timer.h"
#include "hardware/xip_cache.h"
#ifndef NABU_HOST
#include "hardware/irq.h"
#include "hardware/gpio.h"
#include "hardware/dma.h"
#include "hardware/pio.h"
#include "hardware/structs/scb.h"
#include "hardware/structs/io_bank0.h"
#endif

#include "intercore.h"
#include "ESP.h"
#include "drivers/NABU/NabuPC.h"
#include "drivers/NABU/NabuConsole.h"
#include "drivers/NABU/NabuMenu.h"
#include "drivers/NABU/NabuF18A.h"
#include "drivers/NABU/NabuApp.h"
#include "drivers/NABU/NabuNative.h"
#include "drivers/NABU/NabuNet.h"

#ifdef NABU_HOST
#include <windows.h>
#endif

#ifndef NABU_HOST
#define NAT_PSRAM       __attribute__((section(".psram.native")))     // Not in SRAM, which is full.
#else
#define NAT_PSRAM
#endif
#define NAT_STACK       (16 * 1024)                     // The program's own, in SRAM.
#define NAT_DIRBUF      8193                            // One page of the ESP32's listing.
#define NAT_SCRATCH     (16 * 1024)                     // At the end of NNAT_MEM: the listing buffer, the port API's.
#define NAT_FILE_LEAVE  (384 * 1024)                   // Below a zip's game (NabuNative_FileAt), at least: the plugin and its
                                                        // memory (the SNES's 290K beside a 4M game).
#define NSD_ARGS        1536                            // Of the port API: its arguments,
#define NSD_STREAM      2304                            // its results.
#define NSD_MAXDATA     1024

enum { NS_OFF, NS_LOAD, NS_RUN, NS_DONE };

static t_Z80CPU    *natCpu;
static int          natState;
static char         natPath[NAPP_PATH_LEN] NAT_PSRAM;
static char         natFile[NAPP_PATH_LEN] NAT_PSRAM;   // The file a plugin was started for, "" = none.
static uint8_t     *natData NAT_PSRAM;                  // Its bytes in PSRAM (a zip's game, NabuNative_SetFile), NULL = on the card,
static uint32_t     natDataLen NAT_PSRAM;               // and how many.
static t_NappApi    natApi NAT_PSRAM;
static t_NappMain   natMain;
static uint8_t     *natMem, *natMemEnd;                 // PSRAM: NNAT_MEM to the end.
static char        *natDirBuf;                          // Its last NAT_DIRBUF bytes.
static const char  *natErr;
static uint64_t     natT0;

// ---------------------------------------------------------------------------
// The bus. Each access whole: an interrupt (a program's timer, the HCCA's) may use it too. The PSG's address
// register is one for both: each side's choice is kept, and put back before its data goes (natPsgSel).
// ---------------------------------------------------------------------------
static volatile uint8_t natPsgLatch = 0xFF;             // What the PSG's address register has (FFh: not known).
static uint8_t          natPsgSel[2] = { 0xFF, 0xFF };  // The program's, the interrupts'.
static volatile bool    natHccaOn;
static volatile uint8_t natHccaMask;                    // PSG port A (the interrupts the encoder tells of): ours then.
#ifdef NABU_HOST
static bool             natPumping;                     // natTimerPump: as an interrupt.
#endif

static inline int natInIrq(void)
{
#ifdef NABU_HOST
    return natPumping ? 1 : 0;
#else
    uint32_t ipsr;
    __asm volatile ("mrs %0, ipsr" : "=r" (ipsr));
    return (ipsr & 0x1FF) != 0 ? 1 : 0;
#endif
}

static inline uint32_t natBusLock(void)
{
#ifndef NABU_HOST
    return save_and_disable_interrupts();
#else
    return 0;
#endif
}

static inline void natBusUnlock(uint32_t s)
{
#ifndef NABU_HOST
    restore_interrupts(s);
#else
    (void)s;
#endif
}

static void natPsgAt(uint8_t r)                         // With interrupts off.
{
    if (natPsgLatch != r)
    {
        Z80CPU_writePhysicalIO(natCpu, NABU_IO_PSG_ADDR, r);
        natPsgLatch = r;
    }
}

static uint8_t natIn(uint16_t port)
{
    uint8_t  v;
    uint32_t s = natBusLock();
    if ((port & 0xFE) == NABU_IO_VDP_DATA)
        v = natApi.vdp == NAPP_VDP_TMS ? NabuPC_VDP(natCpu, true, port & 0xFF, 0) : NabuPC_VDPFast(natCpu, true, port & 0xFF, 0);
    else
    {
        if ((port & 0xFF) == NABU_IO_PSG_DATA && natPsgSel[natInIrq()] != 0xFF)
            natPsgAt(natPsgSel[natInIrq()]);
        v = Z80CPU_readPhysicalIO(natCpu, port);
    }
    natBusUnlock(s);
    return v;
}

static bool natCards;
bool NabuNative_UsedCards(void)
{
    return natCards;
}

static void natOut(uint16_t port, uint8_t value)
{
    if ((port & 0xFF) >= 0xC0)
        natCards = true;
    uint32_t s = natBusLock();
    if ((port & 0xFE) == NABU_IO_VDP_DATA)                // A TMS9918A's gap; not an F18A's (NabuPC_VDPFast).
        (void)(natApi.vdp == NAPP_VDP_TMS ? NabuPC_VDP(natCpu, false, port & 0xFF, value) : NabuPC_VDPFast(natCpu, false, port & 0xFF, value));
    else if ((port & 0xFF) == NABU_IO_PSG_ADDR)
    {
        natPsgSel[natInIrq()] = value;
        Z80CPU_writePhysicalIO(natCpu, port, value);
        natPsgLatch = value;
    }
    else if ((port & 0xFF) == NABU_IO_PSG_DATA)
    {
        if (natPsgSel[natInIrq()] != 0xFF)
            natPsgAt(natPsgSel[natInIrq()]);
        if (natHccaOn && natPsgLatch == 7)              // Port A out, B in: the HCCA's.
            value = (uint8_t)((value & 0x3F) | 0x40);
        if (natHccaOn && natPsgLatch == 14)             // Its interrupts: the firmware's.
            value = natHccaMask;
        Z80CPU_writePhysicalIO(natCpu, port, value);
    }
    else
        Z80CPU_writePhysicalIO(natCpu, port, (port & 0xFF) == NABU_IO_CONTROL && NabuMenu_SaverOn ? value | NABU_CTRL_VIDEO : value);
    natBusUnlock(s);
}

// The console's keyboard poll (bus reads) as one access.
static void natConIdle(void)
{
    uint32_t s = natBusLock();
    NabuConsole_Idle(natCpu);
    natBusUnlock(s);
}


// ---------------------------------------------------------------------------
// The SD card: Core 0 does it, a job at a time.
// ---------------------------------------------------------------------------
enum { NJ_READ, NJ_SIZE, NJ_WRITE, NJ_WRITEAT, NJ_DIR, NJ_TIME, NJ_CALL };
typedef struct
{
    uint8_t     op;
    bool        ok, isDir;
    const char *path;
    uint32_t    at, len;
    uint8_t    *buf;
    int         got;
    uint32_t    id;
    uint64_t    epoch;
    void      (*fn)(void *ctx);                         // NJ_CALL: the program's.
    void       *ctx;
} t_NatJob;
static t_NatJob natJob NAT_PSRAM;

static void natJobRun(void *ctx)
{
    t_NatJob *j = ctx;
    switch (j->op)
    {
        case NJ_READ:
            j->got = ESP_readFileAt(j->path, j->at, j->buf, j->len);
            j->ok  = j->got >= 0;
            break;
        case NJ_SIZE:
            j->ok = ESP_fileSize(j->path, &j->len, &j->isDir);
            break;
        case NJ_WRITE:
            j->ok = ESP_writeFile(j->path, j->buf, (int)j->len);
            break;
        case NJ_WRITEAT:
            j->ok = true;
            for (uint32_t i = 0; i < j->len && j->ok; i += 512)
                j->ok = ESP_writeSector(j->path, (int)(j->at + i), j->buf + i, (int)(j->len - i < 512 ? j->len - i : 512));
            break;
        case NJ_DIR:
            j->got = ESP_readDirAt(j->path, j->at, (char *)j->buf, (int)j->len);
            j->ok  = j->got >= 0;
            break;
        case NJ_TIME:
            j->ok = ESP_getTime(&j->epoch, &j->isDir);
            break;
        case NJ_CALL:
            j->fn(j->ctx);
            j->ok = true;
            break;
    }
    __dmb();
}

// Tries times, waiting wait microseconds a time (a job that is not done again: 1).
static bool natJobFor(int tries, uint64_t wait)
{
    t_Z80CPU *cpu = natCpu;
    for (int t = 0; t < tries; t++)
    {
        t_CoreMsg msg;
        memset(&msg, 0, sizeof(msg));
        msg.type      = MSG_CORE0_JOB;
        msg.context   = &natJob;
        msg.requestId = ++natJob.id;
        msg.jobOp.fn  = natJobRun;
        msg.jobOp.ctx = &natJob;
        natJob.ok     = false;
        __dmb();
        if (!queue_try_add(&cpu->requestQueue, &msg))
            continue;
        uint64_t until = time_us_64() + wait;
        while (time_us_64() < until)
        {
#ifdef NABU_HOST
            NabuHost_Core0();
#endif
            uint32_t s = natBusLock();
            NabuConsole_Idle(cpu);
            natBusUnlock(s);
            if (!queue_try_peek(&cpu->responseQueue, &msg) || msg.type != MSG_JOB_COMPLETE)
            {
#ifndef NABU_HOST
                tight_loop_contents();
#endif
                continue;
            }
            queue_try_remove(&cpu->responseQueue, &msg);
            if (msg.context == &natJob && msg.requestId == natJob.id)
            {
                __dmb();
                return natJob.ok;
            }
        }
    }
    return false;
}

static bool natJobDo(void)
{
    return natJobFor(3, 8000000);
}

static bool natPathOk(const char *path)
{
    return path != NULL && strlen(path) < MAX_IC_FILENAME_LEN;
}

// The file a plugin was started for, unpacked from a zip: from the PSRAM, not the card.
static bool natIsData(const char *path)
{
    return natData != NULL && path != NULL && strcmp(path, natFile) == 0;
}

static int natSdRead(const char *path, uint32_t at, void *buf, uint32_t len)
{
    if (natIsData(path))
    {
        uint32_t n = at >= natDataLen ? 0 : natDataLen - at < len ? natDataLen - at : len;
        if (n > 0 && buf != natData + at)
            memmove(buf, natData + at, n);
        return (int)n;
    }
    if (!natPathOk(path))
        return -1;
    natJob.op   = NJ_READ;
    natJob.path = path;
    natJob.at   = at;
    natJob.buf  = buf;
    natJob.len  = len;
    natJob.got  = -1;
    return natJobDo() ? natJob.got : -1;
}

static bool natTime(uint64_t *epoch, bool *synced)
{
    natJob.op    = NJ_TIME;
    natJob.epoch = 0;
    natJob.isDir = false;                               // Here: synced.
    bool ok = natJobDo();
    if (epoch != NULL)
        *epoch = ok ? natJob.epoch : 0;
    if (synced != NULL)
        *synced = ok && natJob.isDir;
    return ok;
}

static bool natSdSize(const char *path, uint32_t *size, bool *isDir)
{
    if (natIsData(path))
    {
        if (size != NULL)
            *size = natDataLen;
        if (isDir != NULL)
            *isDir = false;
        return true;
    }
    if (!natPathOk(path))
        return false;
    natJob.op    = NJ_SIZE;
    natJob.path  = path;
    natJob.len   = 0;
    natJob.isDir = false;
    bool ok = natJobDo();
    if (size != NULL)
        *size = ok ? natJob.len : 0;
    if (isDir != NULL)
        *isDir = ok && natJob.isDir;
    return ok;
}

static bool natSdWrite(const char *path, const void *buf, uint32_t len)
{
    if (!natPathOk(path))
        return false;
    natJob.op   = NJ_WRITE;
    natJob.path = path;
    natJob.buf  = (uint8_t *)buf;
    natJob.len  = len;
    return natJobDo();
}

static bool natSdWriteAt(const char *path, uint32_t at, const void *buf, uint32_t len)
{
    if (!natPathOk(path))
        return false;
    natJob.op   = NJ_WRITEAT;
    natJob.path = path;
    natJob.at   = at;
    natJob.buf  = (uint8_t *)buf;
    natJob.len  = len;
    return natJobDo();
}

// The ESP32's listing, "  <DIR>  name" or "  %7ld name" a line, made into entries.
static int natSdList(const char *dir, uint32_t start, t_NappDirEnt *out, int max)
{
    if (!natPathOk(dir) || out == NULL || max <= 0)
        return -1;
    natJob.op   = NJ_DIR;
    natJob.path = dir;
    natJob.at   = start;
    natJob.buf  = (uint8_t *)natDirBuf;
    natJob.len  = NAT_DIRBUF - 1;
    if (!natJobDo())
        return -1;
    natDirBuf[natJob.got > 0 && natJob.got < NAT_DIRBUF ? natJob.got : 0] = '\0';

    int n = 0;
    for (char *p = natDirBuf; *p != '\0' && n < max;)
    {
        char *nl = strchr(p, '\n');
        if (nl != NULL)
            *nl = '\0';
        char *line = p;
        p = nl != NULL ? nl + 1 : p + strlen(p);

        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == ' '))
            line[--len] = '\0';
        while (*line == ' ')
            line++;
        t_NappDirEnt *e = &out[n];
        char         *name;
        if (strncmp(line, "<DIR>", 5) == 0)
        {
            e->isDir = 1;
            e->size  = 0;
            name     = line + 5;
        }
        else
        {
            e->isDir = 0;
            e->size  = (uint32_t)strtoul(line, &name, 10);
            if (name == line)
                continue;
        }
        while (*name == ' ')
            name++;
        if (*name == '\0' || strlen(name) >= NAPP_ENT_NAME || strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
            continue;
        strcpy(e->name, name);
        n++;
    }
    return n;
}

// ---------------------------------------------------------------------------
// Interrupts: timer 1's alarms 1-3 (0 is pcprof.c's; 1-3 the drivers' that cannot run with a program), any free
// interrupt. All of it undone in natUndo: the program's code is gone after it.
// ---------------------------------------------------------------------------
#define NAT_IRQS        8
typedef struct
{
    void      (*fn)(void *ctx);
    void       *ctx;
    uint32_t    hz;
    uint32_t    next, step, frac, fracStep;             // Microseconds, and 1/65536ths of one.
    uint32_t    acc;                                    // The host build's: hz a scan line, 15720 a call.
} t_NatTimer;
static t_NatTimer natTimers[NAPP_TIMERS] NAT_PSRAM;
static volatile uint8_t natTimerOn;                     // Bit t: natTimers[t] runs.

#ifndef NABU_HOST
typedef struct { int irq; uint32_t old; bool wasOn; } t_NatIrq;
static t_NatIrq natIrqs[NAT_IRQS] NAT_PSRAM;
static int      natIrqCount;
extern void     __unhandled_user_irq(void);

static uint32_t *natVector(int irq)
{
    return &((uint32_t *)scb_hw->vtor)[VTABLE_FIRST_IRQ + irq];
}

// Its handler, the old one kept to put back. A vector table both cores have: only those not in use.
static bool natIrqSet(int irq, void (*handler)(void), bool any)
{
    int i;
    for (i = 0; i < natIrqCount && natIrqs[i].irq != irq; i++)
        ;
    if (i == natIrqCount)
    {
        if (natIrqCount == NAT_IRQS || (!any && *natVector(irq) != (uint32_t)(uintptr_t)__unhandled_user_irq))
            return false;
        natIrqs[i].irq   = irq;
        natIrqs[i].old   = *natVector(irq);
        natIrqs[i].wasOn = irq_is_enabled((uint)irq);
        natIrqCount++;
    }
    irq_set_enabled((uint)irq, false);
    *natVector(irq) = (uint32_t)(uintptr_t)handler;
    __dsb();
    irq_set_enabled((uint)irq, true);
    return true;
}

static void natIrqUndo(int i)
{
    int irq = natIrqs[i].irq;
    if (irq > (int)TIMER1_IRQ_0 && irq <= (int)TIMER1_IRQ_3)   // Its alarm too: not armed, no interrupt.
    {
        uint32_t bit = 1u << (irq - (int)TIMER1_IRQ_0);
        hw_clear_bits(&timer1_hw->inte, bit);
        timer1_hw->armed = bit;
        timer1_hw->intr  = bit;
    }
    irq_set_enabled((uint)natIrqs[i].irq, false);
    *natVector(natIrqs[i].irq) = natIrqs[i].old;
    __dsb();
    irq_clear((uint)natIrqs[i].irq);
    irq_set_enabled((uint)natIrqs[i].irq, natIrqs[i].wasOn);
    natIrqs[i] = natIrqs[--natIrqCount];
}

static void __func_in_RAM(natTimerIsr)(void)
{
    uint32_t hit = timer1_hw->ints & (0x0Eu);
    for (int t = 0; t < NAPP_TIMERS; t++)
    {
        uint32_t bit = 2u << t;
        if (!(hit & bit))
            continue;
        timer1_hw->intr = bit;
        t_NatTimer *n = &natTimers[t];
        if (!(natTimerOn & (1u << t)))
            continue;
        n->frac += n->fracStep;
        n->next += n->step + (n->frac >> 16);
        n->frac &= 0xFFFF;
        if ((int32_t)(n->next - timer1_hw->timerawl) < 3)      // Late (it took long): on from now.
            n->next = timer1_hw->timerawl + 3;
        timer1_hw->alarm[1 + t] = n->next;
        n->fn(n->ctx);
    }
}
#endif

static int natTimerStart(uint32_t hz, void (*fn)(void *ctx), void *ctx)
{
    if (hz == 0 || hz > 200000 || fn == NULL)
        return -1;
    for (int t = 0; t < NAPP_TIMERS; t++)
    {
        if (natTimerOn & (1u << t))
            continue;
#ifndef NABU_HOST
        bool owned = false;                             // The program's by irq(): its own use of the alarm.
        for (int i = 0; i < natIrqCount; i++)           // (Not timerStart's own, from before.)
            owned = owned || (natIrqs[i].irq == (int)TIMER1_IRQ_1 + t && *natVector(natIrqs[i].irq) != (uint32_t)(uintptr_t)natTimerIsr);
        if (owned)
            continue;
#endif
        t_NatTimer *n = &natTimers[t];
        n->fn       = fn;
        n->ctx      = ctx;
        n->hz       = hz;
        n->step     = 1000000u / hz;
        n->fracStep = (uint32_t)((((uint64_t)(1000000u % hz)) << 16) / hz);
        n->frac     = 0;
        n->acc      = 0;
#ifndef NABU_HOST
        uint irq = TIMER1_IRQ_1 + (uint)t;
        if (!natIrqSet((int)irq, natTimerIsr, true))
            return -1;
        timer1_hw->intr = 2u << t;
        hw_set_bits(&timer1_hw->inte, 2u << t);
        n->next = timer1_hw->timerawl + n->step;
        natTimerOn |= (uint8_t)(1u << t);
        timer1_hw->alarm[1 + t] = n->next;
#else
        natTimerOn |= (uint8_t)(1u << t);
#endif
        return t;
    }
    return -1;
}

static void natTimerStop(int t)
{
    if (t < 0 || t >= NAPP_TIMERS || !(natTimerOn & (1u << t)))
        return;
#ifndef NABU_HOST
    hw_clear_bits(&timer1_hw->inte, 2u << t);
    timer1_hw->armed = 2u << t;                         // Disarmed (written 1).
    timer1_hw->intr  = 2u << t;
#endif
    natTimerOn &= (uint8_t)~(1u << t);
#ifndef NABU_HOST
    for (int i = 0; i < natIrqCount; i++)
    {
        if (natIrqs[i].irq == (int)(TIMER1_IRQ_1 + (uint)t))
        {
            natIrqUndo(i);
            break;
        }
    }
#endif
}

#ifdef NABU_HOST
// A scan line of the host build (15720 a second): the timers due in it, before the program's.
static void natHccaService(void);
static void natTimerPump(void)
{
    natPumping = true;
    natHccaService();
    for (int t = 0; t < NAPP_TIMERS; t++)
    {
        t_NatTimer *n = &natTimers[t];
        if (!(natTimerOn & (1u << t)))
            continue;
        n->acc += n->hz;
        while (n->acc >= 15720 && (natTimerOn & (1u << t)))
        {
            n->acc -= 15720;
            n->fn(n->ctx);
        }
    }
    natPumping = false;
}
#endif

static uint32_t natLock(void)
{
#ifndef NABU_HOST
    return save_and_disable_interrupts();
#else
    return 0;
#endif
}

static void natUnlock(uint32_t saved)
{
#ifndef NABU_HOST
    restore_interrupts(saved);
#else
    (void)saved;
#endif
}

static bool natIrq(int irq, void (*handler)(void))
{
#ifndef NABU_HOST
    if (irq < 0 || irq >= NUM_IRQS || irq == (int)TIMER1_IRQ_0)
        return false;                                   // Timer 1's alarm 0: pcprof.c's.
    bool alarm = irq > (int)TIMER1_IRQ_0 && irq <= (int)TIMER1_IRQ_3;
    if (alarm && (natTimerOn & (1u << (irq - (int)TIMER1_IRQ_1))))
        return false;                                   // timerStart's now.
    if (handler != NULL)                                // An alarm's: the firmware's drivers' may be there.
        return natIrqSet(irq, handler, alarm);
    for (int i = 0; i < natIrqCount; i++)
    {
        if (natIrqs[i].irq == irq)
        {
            natIrqUndo(i);
            return true;
        }
    }
    return false;
#else
    (void)irq;
    (void)handler;
    return false;
#endif
}

// ---------------------------------------------------------------------------
// The HCCA, the program's: the firmware moves its bytes, from the NABU's /INT (GPIO 33, low while the encoder has
// an interrupt for it: Core 1's, level) as they come. Its interrupts are port A's bits 7 (a byte came) and 6 (it can
// send: only while there is something to). The host build does it each scan line.
// ---------------------------------------------------------------------------
#define NAT_HRX         8192
#define NAT_HTX         2048
#define NAT_PIN_INT     33
static uint8_t           natHrx[NAT_HRX] NAT_PSRAM, natHtx[NAT_HTX] NAT_PSRAM;
static volatile uint16_t natHrxIn, natHrxOut, natHtxIn, natHtxOut;
static volatile uint32_t natHccaLostN;
static bool              natWasReset;                   // The NABU's reset button ended it (natResetLook).
#ifdef NABU_HOST
static LPVOID            natMainFiber, natAppFiber;
#endif
static bool              natHccaIrqOn;

static void natHccaSetMask(uint8_t m)                   // With interrupts off.
{
    natHccaMask = m;
    natPsgAt(14);
    Z80CPU_writePhysicalIO(natCpu, NABU_IO_PSG_DATA, m);
}

// What the encoder has for us, done (interrupts off).
static void natHccaService(void)
{
    if (!natHccaOn)
        return;
    for (int i = 0; i < 32; i++)
    {
        natPsgAt(15);
        uint8_t st = Z80CPU_readPhysicalIO(natCpu, NABU_IO_PSG_DATA);
        if (!(st & 1))
            break;
        if ((st & 0x0E) == 0x00)                        // A byte.
        {
            uint8_t  b = Z80CPU_readPhysicalIO(natCpu, NABU_IO_HCCA);
            uint16_t n = (uint16_t)((natHrxIn + 1) % NAT_HRX);
            if (n == natHrxOut)
                natHccaLostN++;
            else
            {
                natHrx[natHrxIn] = b;
                natHrxIn = n;
            }
        }
        else if ((st & 0x0E) == 0x02)                   // Room to send.
        {
            if (natHtxOut != natHtxIn)
            {
                Z80CPU_writePhysicalIO(natCpu, NABU_IO_HCCA, natHtx[natHtxOut]);
                natHtxOut = (uint16_t)((natHtxOut + 1) % NAT_HTX);
            }
            if (natHtxOut == natHtxIn)
                natHccaSetMask(0x80);
        }
        else                                            // Not ours: only ours may tell.
        {
            natHccaSetMask(natHtxOut != natHtxIn ? 0xC0 : 0x80);
            break;
        }
    }
}

#ifndef NABU_HOST
static void __func_in_RAM(natHccaIrq)(void)            // IO_IRQ_BANK0's, both cores': Core 1's GPIO 33 only.
{
    if (get_core_num() != 1)
        return;
    if (!((io_bank0_hw->proc1_irq_ctrl.ints[NAT_PIN_INT / 8] >> (4 * (NAT_PIN_INT % 8))) & GPIO_IRQ_LEVEL_LOW))
        return;
    natHccaService();
}
#endif

static void natHccaPoll(void)                           // In idle(): if there is no interrupt for it.
{
    if (!natHccaOn || natHccaIrqOn)
        return;
    uint32_t s = natBusLock();
    natHccaService();
    natBusUnlock(s);
}

static bool natHccaOpen(void)
{
    if (natHccaOn)
        return true;
    uint32_t s = natBusLock();
    natHrxIn = natHrxOut = natHtxIn = natHtxOut = 0;
    natHccaLostN = 0;
    natPsgAt(7);                                        // Port A out, B in; the tones as they were not known: off.
    Z80CPU_writePhysicalIO(natCpu, NABU_IO_PSG_DATA, 0x7F);
    natHccaOn = true;
    natHccaSetMask(0x80);
    natBusUnlock(s);
#ifndef NABU_HOST
    gpio_add_raw_irq_handler(NAT_PIN_INT, natHccaIrq);
    gpio_set_irq_enabled(NAT_PIN_INT, GPIO_IRQ_LEVEL_LOW, true);
    irq_set_enabled(IO_IRQ_BANK0, true);
    natHccaIrqOn = true;
#endif
    return true;
}

// What was written goes out before the program does: half a command, and the adapter takes the next program's bytes for
// the rest of it. In the program (the host build: in its fiber).
static uint64_t natMicros(void);
static void natHccaDrain(void)
{
    uint64_t t0 = natMicros(), last = t0;               // last: when the queue still had some.
    while (natHccaOn && natMicros() - t0 < 250000 && natMicros() - last < 1000)
    {
        if (natHtxOut != natHtxIn)                      // Then the two bytes the UART may still have.
            last = natMicros();
#ifdef NABU_HOST
        SwitchToFiber(natMainFiber);
#endif
        natHccaPoll();
    }
}

static void natHccaClose(void)
{
    if (!natHccaOn)
        return;
#ifndef NABU_HOST
    if (!natWasReset)
        natHccaDrain();                                 // (The host build: natLeave, natFiber.)
    if (natHccaIrqOn)
    {
        gpio_set_irq_enabled(NAT_PIN_INT, GPIO_IRQ_LEVEL_LOW, false);
        gpio_remove_raw_irq_handler(NAT_PIN_INT, natHccaIrq);
        natHccaIrqOn = false;
    }
#endif
    uint32_t s = natBusLock();
    natHccaSetMask(0);
    natHccaOn = false;
    natBusUnlock(s);
}

static int natHccaRead(void *buf, int max)
{
    uint8_t *b = buf;
    int      n = 0;
    natHccaPoll();
    while (n < max && natHrxOut != natHrxIn)
    {
        b[n++] = natHrx[natHrxOut];
        natHrxOut = (uint16_t)((natHrxOut + 1) % NAT_HRX);
    }
    return n;
}

static int natHccaWrite(const void *buf, int len)
{
    const uint8_t *b = buf;
    int            n = 0;
    if (!natHccaOn)
        return 0;
    while (n < len)
    {
        uint16_t next = (uint16_t)((natHtxIn + 1) % NAT_HTX);
        if (next == natHtxOut)
            break;
        natHtx[natHtxIn] = b[n++];
        natHtxIn = next;
    }
    if (n > 0)
    {
        uint32_t s = natBusLock();
        if (natHccaMask != 0xC0)
            natHccaSetMask(0xC0);                       // Tell when it can send.
        natHccaService();
        natBusUnlock(s);
    }
    return n;
}

static int natHccaAvail(void)
{
    natHccaPoll();
    return (int)((natHrxIn + NAT_HRX - natHrxOut) % NAT_HRX);
}

static int natHccaRoom(void)
{
    return (int)((natHtxOut + NAT_HTX - natHtxIn - 1) % NAT_HTX);
}

static uint32_t natHccaLost(void)
{
    return natHccaLostN;
}

// What the program got, given back: when it has ended, however it ended.
static void natUndo(void)
{
    natHccaClose();
    for (int t = 0; t < NAPP_TIMERS; t++)
        natTimerStop(t);
#ifndef NABU_HOST
    while (natIrqCount > 0)
        natIrqUndo(natIrqCount - 1);
#endif
}

static bool natCore0(void (*fn)(void *ctx), void *ctx)
{
    if (fn == NULL)
        return false;
    natJob.op  = NJ_CALL;
    natJob.fn  = fn;
    natJob.ctx = ctx;
    return natJobFor(1, 600000000ull);                  // Not again: it may not be one to do twice.
}

// ---------------------------------------------------------------------------
// The firmware's functions and data a program may have by name (sym). More can be added at the end; none taken away.
// ---------------------------------------------------------------------------
#define NAT_X(f)        { #f, (void *)&f }
static const struct { const char *name; void *addr; } natExports[] =
{
    { "cpu", (void *)&natCpu },
    NAT_X(Z80CPU_readPhysicalIO), NAT_X(Z80CPU_writePhysicalIO), NAT_X(Z80CPU_readPhysicalMem), NAT_X(Z80CPU_writePhysicalMem),
    NAT_X(NabuPC_VDP), NAT_X(NabuPC_VDPFast),
    NAT_X(phys), NAT_X(physReg), NAT_X(physRegKnown), NAT_X(physPal),
    NAT_X(f18Ctl), NAT_X(f18Reg), NAT_X(f18RegNow), NAT_X(f18Put), NAT_X(f18Colour), NAT_X(f18Palette), NAT_X(f18Unlock),
    NAT_X(NabuF18A_Identify),
    NAT_X(NabuMenu_Font), NAT_X(NabuConsole_Joy), NAT_X(NabuConsole_Key), NAT_X(NabuConsole_Idle),
    NAT_X(ESP_readFileAt), NAT_X(ESP_writeFile), NAT_X(ESP_writeSector), NAT_X(ESP_fileSize),
    NAT_X(ESP_readDirAt), NAT_X(ESP_getTime),
    NAT_X(ESP_netCfg), NAT_X(ESP_netSocket), NAT_X(ESP_netSend), NAT_X(ESP_netRecv), NAT_X(ESP_netSendTo),
    NAT_X(ESP_netRecvFrom), NAT_X(ESP_netPing),
#ifndef NABU_HOST                                       // Not in the host build: NULL there.
    NAT_X(ESP_readSector),
    NAT_X(irq_set_exclusive_handler), NAT_X(irq_set_enabled), NAT_X(irq_set_priority), NAT_X(irq_remove_handler),
    NAT_X(busy_wait_us),
    NAT_X(gpio_init), NAT_X(gpio_set_function), NAT_X(gpio_set_irq_enabled), NAT_X(gpio_add_raw_irq_handler),
    NAT_X(gpio_remove_raw_irq_handler),
    NAT_X(dma_claim_unused_channel), NAT_X(dma_channel_unclaim),
    NAT_X(pio_claim_unused_sm), NAT_X(pio_sm_unclaim), NAT_X(pio_add_program), NAT_X(pio_remove_program), NAT_X(pio_sm_init),
    NAT_X(z80_run), NAT_X(z80_power), NAT_X(z80_instant_reset), NAT_X(z80_int), NAT_X(z80_nmi),
#endif
};

static void *natSym(const char *name)
{
    if (name == NULL)
        return NULL;
    for (unsigned i = 0; i < sizeof(natExports) / sizeof(natExports[0]); i++)
    {
        if (strcmp(natExports[i].name, name) == 0)
            return natExports[i].addr;
    }
    return NULL;
}

// ---------------------------------------------------------------------------
// The rest of what it is given.
// ---------------------------------------------------------------------------
#ifdef NABU_HOST
static uint64_t natLines;
static bool     natAppEnded;
#else
uint32_t        natSavedSp __attribute__((used));       // Ours, while it runs (natCall, natAbort).
static void     natAbort(int code);
#endif
static bool     natLeaving;
#ifdef NABU_HOST
void picoz80fw_menu_return(void);
#endif

static void natLeave(void)
{
    if (!natWasReset)
        natHccaDrain();
    natLeaving = true;
#ifdef NABU_HOST
    for (;;)
        SwitchToFiber(natMainFiber);                    // Not switched to again: deleted.
#else
    natAbort(-1);
#endif
}

// The NABU's reset button. A program is one long call from Core 1's loop, which is what looks at /RESET: without this
// the program went on, the VDP reset under it (a white screen on a PICO9918), until the power was off. The PIO
// remembers a short press. From idle() and key(): every program calls one of them all the time.
static void natResetLook(void)
{
#ifndef NABU_HOST
    if ((pio2->irq & (1u << 3)) == 0)                   // Z80CPU.c's pio_2.
        return;
#else
    static int at = -1;                                 // For the tests: after so many calls, once.
    if (at < 0)
        at = getenv("NAPP_RESET") != NULL ? atoi(getenv("NAPP_RESET")) : 0;
    if (at == 0 || --at != 0)
        return;
#endif
    natWasReset = true;
    natLeave();
}

static void natHccaPoll(void);
static void natIdle(void)
{
    natResetLook();
#ifdef NABU_HOST
    SwitchToFiber(natMainFiber);                        // A scan line.
#endif
    natConIdle();
    natHccaPoll();
    if (NabuConsole_ExitAsked() || NabuMenu_SaverDue())
        natLeave();
}

// The firmware's clock, from the start (the host build's: the emulated time, as its drivers have it). Never back:
// MAME's time is its CPU's while it runs, ahead of the scan lines' after it (natT0 can be taken then).
static uint64_t natMicrosLast;
static uint64_t natMicros(void)
{
    int64_t us = (int64_t)(time_us_64() - natT0);
    if (us > (int64_t)natMicrosLast)
        natMicrosLast = (uint64_t)us;
    return natMicrosLast;
}

static uint32_t natMillis(void)
{
    return (uint32_t)(natMicros() / 1000);
}

static void natLog(const char *text)
{
#ifdef NABU_HOST
    NabuHost_Log(text);
#else
    debugf("napp: %s\r\n", text);
#endif
}

// The VDP's with the time it needs between accesses.
static int natKey(void)
{
    natResetLook();
    natConIdle();
    if (NabuConsole_ExitAsked())
        natLeave();
    return NabuConsole_Key();
}

// ---------------------------------------------------------------------------
// Loading.
// ---------------------------------------------------------------------------
static uint32_t natCrc(const uint8_t *p, uint32_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    while (len-- > 0)
    {
        crc ^= *p++;
        for (int k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

bool NabuNative_IsApp(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && strcasecmp(dot, ".nap") == 0;
}

// ---------------------------------------------------------------------------
// Plugins: the .nap files in <menu folder>/plugins/ and what their manifests say they open. Core 0 (the menu's
// jobs) scans and asks; nothing else touches the table.
// ---------------------------------------------------------------------------
#define NAT_PLUGINS     128                             // About 0.9K of PSRAM each.
#define NAT_WORDS       128                             // " a b c ": each list, lower case, a space around each word.

typedef struct
{
    char    path[MAX_IC_FILENAME_LEN];
    char    name[NAPP_NAME_LEN];
    char    version[16];
    char    ext[NAT_WORDS];
    char    folder[NAT_WORDS];
    char    folderExt[NAT_WORDS];
    char    names[NAT_WORDS];                           // name=: files of these names.
    char    kinds[NAT_WORDS];                           // kind=: what the menu takes files to be.
} t_NatPlugin;

static struct
{
    int         count;
    char        dir[MAX_IC_FILENAME_LEN];               // "<menu folder>/plugins", as scanned.
    t_NatPlugin p[NAT_PLUGINS];
    char        list[4097];                             // A page of the ESP32's listing.
    uint8_t     head[sizeof(t_NappHeader) + NAPP_MANIFEST_MAX + 1];
} natPl NAT_PSRAM;

// value's words, lower case, into out as " a b c ".
static void natWords(char *out, const char *value)
{
    size_t n = 0;
    out[n++] = ' ';
    for (const char *v = value; *v != '\0' && n < NAT_WORDS - 2; v++)
    {
        char c = *v == '\t' || *v == ',' ? ' ' : (char)tolower((unsigned char)*v);
        if (c == ' ' && out[n - 1] == ' ')
            continue;
        out[n++] = c;
    }
    if (out[n - 1] != ' ')
        out[n++] = ' ';
    out[n] = '\0';
    if (n == 1)
        out[0] = '\0';                                  // None.
}

// Is word (len chars, any case) in the list?
static bool natHas(const char *list, const char *word, size_t len)
{
    char w[48];
    if (list[0] == '\0' || len == 0 || len > sizeof(w) - 3)
        return false;
    w[0] = ' ';
    for (size_t i = 0; i < len; i++)
        w[i + 1] = (char)tolower((unsigned char)word[i]);
    w[len + 1] = ' ';
    w[len + 2] = '\0';
    return strstr(list, w) != NULL;
}

// natPl.head's first got bytes are pl->path's: it is one more, if it is a plugin.
static bool natPluginHead(int got)
{
    t_NatPlugin *pl = &natPl.p[natPl.count];
    t_NappHeader h;
    if (got < (int)sizeof(h))
        return false;
    memcpy(&h, natPl.head, sizeof(h));
    if (h.magic != NAPP_MAGIC || h.abi > NAPP_ABI || h.hdrSize < sizeof(h))
        return false;
    uint32_t end = h.hdrSize < (uint32_t)got ? h.hdrSize : (uint32_t)got;
    natPl.head[end] = '\0';
    h.name[NAPP_NAME_LEN - 1] = '\0';
    snprintf(pl->name, sizeof(pl->name), "%s", h.name);
    pl->version[0] = pl->ext[0] = pl->folder[0] = pl->folderExt[0] = pl->names[0] = pl->kinds[0] = '\0';
    for (char *line = (char *)natPl.head + sizeof(h); line != NULL && *line != '\0';)
    {
        char *nl = strchr(line, '\n');
        if (nl != NULL)
            *nl++ = '\0';
        if (strncmp(line, "version=", 8) == 0)
            snprintf(pl->version, sizeof(pl->version), "%s", line + 8);
        else if (strncmp(line, "ext=", 4) == 0)
            natWords(pl->ext, line + 4);
        else if (strncmp(line, "folder=", 7) == 0)
            natWords(pl->folder, line + 7);
        else if (strncmp(line, "folderext=", 10) == 0)
            natWords(pl->folderExt, line + 10);
        else if (strncmp(line, "name=", 5) == 0)
            natWords(pl->names, line + 5);
        else if (strncmp(line, "kind=", 5) == 0)
            natWords(pl->kinds, line + 5);
        line = nl;
    }
    if (pl->ext[0] == '\0' && pl->folder[0] == '\0' && pl->names[0] == '\0' && pl->kinds[0] == '\0')
        return false;                                         // Opens nothing: a program of its own.
    debugf("NabuNative: plugin '%s' %s:%s;%s;%s;%s;%s\r\n", pl->name, pl->version, pl->ext, pl->folder, pl->folderExt, pl->names, pl->kinds);
    natPl.count++;
    return true;
}

static void natPluginRead(const char *name)
{
    t_NatPlugin *pl = &natPl.p[natPl.count];
    if (snprintf(pl->path, sizeof(pl->path), "%s/%s", natPl.dir, name) < (int)sizeof(pl->path))
        (void)natPluginHead(ESP_readFileAt(pl->path, 0, natPl.head, sizeof(natPl.head) - 1));
}

bool NabuNative_AddPlugin(const char *path, const void *head, int len)
{
    if (natPl.count >= NAT_PLUGINS || path == NULL || len < 0 || strlen(path) >= sizeof(natPl.p[0].path))
        return false;
    if (len > (int)sizeof(natPl.head) - 1)
        len = (int)sizeof(natPl.head) - 1;
    strcpy(natPl.p[natPl.count].path, path);
    memcpy(natPl.head, head, (size_t)len);
    return natPluginHead(len);
}

void NabuNative_Scan(const char *startDir)
{
    char     first[64];
    uint32_t start = 0;

    natPl.count = 0;
    snprintf(natPl.dir, sizeof(natPl.dir), "%s%splugins", startDir, startDir[0] != '\0' ? "/" : "");
    first[0] = '\0';
    while (natPl.count < NAT_PLUGINS)
    {
        int n = ESP_readDirAt(natPl.dir, start, natPl.list, sizeof(natPl.list) - 1);
        if (n <= 0)
            break;
        natPl.list[n < (int)sizeof(natPl.list) ? n : (int)sizeof(natPl.list) - 1] = '\0';
        if (start != 0 && strncmp(first, natPl.list, sizeof(first) - 1) == 0)
            break;                                      // An ESP32 without paging: the first page again.
        snprintf(first, sizeof(first), "%s", natPl.list);
        uint32_t lines = 0;
        for (char *p = natPl.list; *p != '\0' && natPl.count < NAT_PLUGINS;)
        {
            char *nl = strchr(p, '\n');
            if (nl == NULL)
                break;
            *nl = '\0';
            char *line = p;
            p = nl + 1;
            lines++;
            size_t len = strlen(line);
            while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == ' '))
                line[--len] = '\0';
            while (*line == ' ')
                line++;
            if (strncmp(line, "<DIR>", 5) == 0)
                continue;
            char *name;
            strtoul(line, &name, 10);
            while (*name == ' ')
                name++;
            if (name != line && NabuNative_IsApp(name))
                natPluginRead(name);
        }
        if (lines == 0)
            break;
        start += lines;
    }
    debugf("NabuNative: %d plugins in %s%s\r\n", natPl.count, natPl.dir, natPl.count >= NAT_PLUGINS ? " (no room for more)" : "");
    const char *name;
    for (int i = 0; (name = NabuNet_Name(i)) != NULL; i++)      // Those fetched from the network adapter.
    {
        uint32_t       size;
        const uint8_t *d = NabuNative_IsApp(name) ? NabuNet_Find(name, &size) : NULL;
        if (d != NULL)
            NabuNative_AddPlugin(name, d, size < sizeof(natPl.head) ? (int)size : (int)sizeof(natPl.head));
    }
}

const char *NabuNative_PluginFor(const char *path)
{
    if (natPl.count == 0 || NabuNative_IsApp(path))
        return NULL;
    size_t dl = strlen(natPl.dir);
    if (strncasecmp(path, natPl.dir, dl) == 0 && path[dl] == '/')
        return NULL;                                    // The plugins' own files.
    const char *base = strrchr(path, '/');
    base = base != NULL ? base + 1 : path;
    const char *dot = strrchr(base, '.');
    size_t      el  = dot != NULL ? strlen(dot) : 0;
    for (int i = 0; i < natPl.count; i++)
    {
        const t_NatPlugin *pl = &natPl.p[i];
        if (dot != NULL && natHas(pl->ext, dot, el))
            return pl->path;
        if (natHas(pl->names, base, strlen(base)))
            return pl->path;
        if (pl->folder[0] == '\0' || (pl->folderExt[0] != '\0' && (dot == NULL || !natHas(pl->folderExt, dot, el))))
            continue;
        for (const char *f = path, *slash; (slash = strchr(f, '/')) != NULL; f = slash + 1)
        {
            if (natHas(pl->folder, f, (size_t)(slash - f)))
                return pl->path;
        }
    }
    return NULL;
}

bool NabuNative_Named(const char *base)
{
    size_t len = strlen(base);
    for (int i = 0; i < natPl.count; i++)
        if (natHas(natPl.p[i].names, base, len))
            return true;
    return false;
}

// The plugin that takes what the menu found a file to be (kind=), NULL if none. path: the file (not the
// plugins' own).
const char *NabuNative_PluginForKind(const char *kind, const char *path)
{
    if (natPl.count == 0 || kind == NULL || kind[0] == '\0')
        return NULL;
    size_t dl = strlen(natPl.dir);
    if (path != NULL && strncasecmp(path, natPl.dir, dl) == 0 && path[dl] == '/')
        return NULL;
    for (int i = 0; i < natPl.count; i++)
        if (natHas(natPl.p[i].kinds, kind, strlen(kind)))
            return natPl.p[i].path;
    return NULL;
}

int NabuNative_Plugins(void)
{
    return natPl.count;
}

#ifndef NABU_HOST
extern uint8_t __plugin_sega[], __plugin_end[];         // The plugins' place in SRAM (main_memmap_partition_*.ld).
#endif

static uint32_t natAlign(uint32_t v, uint32_t a)
{
    return (v + a - 1) & ~(a - 1);
}

// Read, check, place and relocate it. NULL: it is ready.
static const char *natLoad(void)
{
    uint32_t size  = 0;
    bool     isDir = false;
    if (!natSdSize(natPath, &size, &isDir) || isDir)
        return "Cannot find the program";
    uint32_t room = (uint32_t)(natMemEnd - natMem);
    if (size < sizeof(t_NappHeader) || size > room / 2)
        return size < sizeof(t_NappHeader) ? "Not a program (too short)" : "Program too big";

    // The file at the top of the memory, so it can come down to its place.
    uint8_t *file = natMem + ((room - size) & ~63u);
    if (natSdRead(natPath, 0, file, size) != (int)size)
        return "Cannot read the program";
    t_NappHeader h;
    memcpy(&h, file, sizeof(h));
    if (h.magic != NAPP_MAGIC)
        return "Not a native program";
    if (h.abi > NAPP_ABI)
        return "Needs newer firmware";
    if (h.hdrSize < sizeof(t_NappHeader) || (h.imageSize & 3) != 0 || h.hdrSize > size ||
        h.imageSize > size - h.hdrSize || h.relocCount > (size - h.hdrSize - h.imageSize) / 4 ||
        h.entry >= h.imageSize || (h.entry & 1) == 0 || h.bssSize > room)
        return "Program file is damaged";
    const uint8_t *image  = file + h.hdrSize;
    const uint8_t *relocs = image + h.imageSize;
    uint32_t       farSize = 0, farBss = 0, tail = size - h.hdrSize - h.imageSize - h.relocCount * 4;
    const uint8_t *farImage = NULL;
    if (h.flags & NAPP_F_FAR)                           // Its far part: after the table, sizes then the image.
    {
        if (tail < 8)
            return "Program file is damaged";
        memcpy(&farSize, relocs + h.relocCount * 4, 4);
        memcpy(&farBss, relocs + h.relocCount * 4 + 4, 4);
        if ((farSize & 3) != 0 || farSize > tail - 8 || farBss > room)
            return "Program file is damaged";
        farImage = relocs + h.relocCount * 4 + 8;
    }
    if (h.crc != 0 && natCrc(image, h.imageSize + h.relocCount * 4 + ((h.flags & NAPP_F_FAR) ? 8 + farSize : 0)) != h.crc)
        return "Program file is damaged (CRC)";
    h.name[NAPP_NAME_LEN - 1] = '\0';

    uint32_t need = natAlign(h.imageSize + h.bssSize, 64);
    uint8_t *base = NULL;
    natApi.inSram = false;
#ifndef NABU_HOST
    uint32_t sram = (uint32_t)(__plugin_end - __plugin_sega);
    if (!(h.flags & NAPP_F_PSRAM) && need + NAT_STACK <= sram)
    {
        base          = __plugin_sega;
        natApi.inSram = true;
    }
#else
    // As the Pico: the program and its work in "SRAM" (the PC runs its own build of it, the image is not used), so
    // as much is left for napp_alloc().
    static uint8_t natHostSram[0x4F120 - 0x110];        // __plugin_end - __plugin_sega
    if (!(h.flags & NAPP_F_PSRAM) && need + NAT_STACK <= sizeof(natHostSram))
    {
        base          = natHostSram;
        natApi.inSram = true;
    }
#endif
    uint8_t *memFree = natMem;
    if (base == NULL)
    {
        if (need > (uint32_t)(file - natMem))
            return "Program too big";
        base    = natMem;
        memFree = natMem + need;
    }
    // The far part after it, in PSRAM: the file is at the top, above both (each comes down, or the image went to
    // SRAM), so the table is read before anything reaches it.
    uint8_t *farAt   = memFree;
    uint32_t farNeed = natAlign(farSize + farBss, 64);
    if (farNeed > (uint32_t)(file - farAt))
        return "Program too big";
    memFree += farNeed;
    memmove(base, image, h.imageSize);                  // Down, if it is in PSRAM: it was above.
    if (farSize > 0)
        memmove(farAt, farImage, farSize);
    for (uint32_t i = 0; i < h.relocCount; i++)
    {
        uint32_t ent, off;
        memcpy(&ent, relocs + i * 4, 4);
        off = ent & ~3u;
        uint8_t *in  = (ent & 2) ? farAt : base;
        uint32_t len = (ent & 2) ? farSize : h.imageSize;
        if (len < 4 || off > len - 4 || ((ent & 3) != 0 && !(h.flags & NAPP_F_FAR)))
            return "Program file is damaged (relocation)";
        *(uint32_t *)(in + off) += (ent & 1) ? (uint32_t)(uintptr_t)farAt - NAPP_FAR_BASE : (uint32_t)(uintptr_t)base;
    }
    memset(base + h.imageSize, 0, h.bssSize);
    if (farBss > 0)
        memset(farAt + farSize, 0, farBss);

    natApi.mem    = memFree;
    natApi.memLen = (uint32_t)(natMemEnd - memFree);
#ifndef NABU_HOST
    __dsb();
    xip_cache_clean_all();
    __isb();
    natMain = (t_NappMain)(uintptr_t)(base + h.entry);
#else
    natMain = NabuHost_NativeApp(h.name);
    if (natMain == NULL)
        return "Not built into the PC build";
    memset(natApi.mem, 0, natApi.memLen < 0x10000 ? natApi.memLen : 0x10000);
#endif
    debugf("NabuNative: '%s' at %08lx, %lu+%lu bytes, %lu relocations, %s\r\n", h.name, (unsigned long)(uintptr_t)base,
           (unsigned long)h.imageSize, (unsigned long)h.bssSize, (unsigned long)h.relocCount, natApi.inSram ? "SRAM" : "PSRAM");
    if (farSize + farBss > 0)
        debugf("NabuNative: its far part at %08lx, %lu+%lu bytes\r\n", (unsigned long)(uintptr_t)farAt, (unsigned long)farSize, (unsigned long)farBss);
    return NULL;
}

// ---------------------------------------------------------------------------
// Running it.
// ---------------------------------------------------------------------------
#ifndef NABU_HOST
// entry(api) on the stack at top; back on ours after, with what it returned. Not setjmp(): newlib's brings the
// unwinder into SRAM, which is full.
static int __attribute__((naked, noinline)) natCall(t_NappMain entry, const t_NappApi *api, void *top)
{
    __asm volatile(
        "push  {r4-r11, lr}     \n"
        "vpush {s16-s31}        \n"
        "ldr   r3, =natSavedSp  \n"
        "mov   r12, sp          \n"
        "str   r12, [r3]        \n"
        "mov   sp, r2           \n"
        "mov   r2, r0           \n"
        "mov   r0, r1           \n"
        "blx   r2               \n"
        "ldr   r3, =natSavedSp  \n"
        "ldr   r3, [r3]         \n"
        "mov   sp, r3           \n"
        "vpop  {s16-s31}        \n"
        "pop   {r4-r11, pc}     \n"
        ".ltorg                 \n");
}

// Out of it from anywhere in it (in idle(), key()): natCall returns code.
static void __attribute__((naked, noinline, used)) natAbort(int code)
{
    __asm volatile(
        "ldr   r3, =natSavedSp  \n"
        "ldr   r3, [r3]         \n"
        "mov   sp, r3           \n"
        "vpop  {s16-s31}        \n"
        "pop   {r4-r11, pc}     \n"
        ".ltorg                 \n");
}
#else
static void CALLBACK natFiber(LPVOID arg)
{
    (void)arg;
    natMain(&natApi);
    natHccaDrain();
    natAppEnded = true;
    for (;;)
        SwitchToFiber(natMainFiber);
}
#endif

// A message on the screen, until a key: a load that failed.
static void natVdp(uint8_t v, bool ctrl)
{
    (void)NabuPC_VDP(natCpu, false, ctrl ? NABU_IO_VDP_CTRL : NABU_IO_VDP_DATA, v);
}

static void natVdpAt(uint16_t addr)
{
    natVdp((uint8_t)addr, true);
    natVdp((uint8_t)(0x40 | (addr >> 8)), true);
}

void NabuNative_Text(t_Z80CPU *cpu, const char *line1, const char *line2)
{
    static const uint8_t regs[8] = { 0x00, 0x90, 0x06, 0x80, 0x01, 0x76, 0x00, 0xF1 };   // Text as the menu's: names 1800h, glyphs 0800h.
    natCpu = cpu;
    for (int r = 0; r < 8; r++)
    {
        natVdp(regs[r], true);
        natVdp((uint8_t)(0x80 | r), true);
    }
    natVdpAt(0x0800);
    for (int i = 0; i < 2048; i++)
        natVdp(NabuMenu_Font()[i], false);
    natVdpAt(0x3FFE);                                   // 'M' and the columns, for the tests (mame/test.py).
    natVdp('M', false);
    natVdp(40, false);
    natVdpAt(0x1800);
    for (int i = 0; i < 960; i++)
        natVdp(' ', false);
    const char *lines[2] = { line1, line2 };
    for (int l = 0; l < 2; l++)
    {
        if (lines[l] == NULL)
            continue;
        natVdpAt((uint16_t)(0x1800 + (10 + l * 2) * 40 + 1));
        for (int i = 0; lines[l][i] != '\0' && i < 38; i++)
            natVdp((uint8_t)lines[l][i], false);
    }
}

// A zip's game for the next plugin: at the top of the plugins' PSRAM, below the scratch, 4K aligned.
static uint8_t *natPendData NAT_PSRAM;
static uint32_t natPendLen NAT_PSRAM;
uint8_t *NabuNative_FileAt(t_Z80CPU *cpu, uint32_t size, uint8_t *end)
{
    uint8_t *mem = NNAT_MEM(cpu);
    if (end == NULL)
        end = mem + (size_t)NNAT_BANKS * MEMORY_PAGE_SIZE - NAT_SCRATCH;
    uint32_t room = (uint32_t)(end - mem);
    if (size == 0 || size > room || room - size < NAT_FILE_LEAVE)  // The program and its memory below it.
        return NULL;
    uint8_t *at = (uint8_t *)((uintptr_t)(end - size) & ~(uintptr_t)4095u);
    // Above the .nap's path (NabuConsole.c starts it from the cartridge's bank).
    return at >= &cpu->_z80PSRAM->RAM[(NABU_MSX_CART_BANK + 1) * MEMORY_PAGE_SIZE] ? at : NULL;
}

void NabuNative_SetFile(uint8_t *data, uint32_t size)
{
    natPendData = data;
    natPendLen  = data != NULL ? size : 0;
}

// boot(): what the menu boots next, then the end of the program.
static bool natBoot(const char *path)
{
    if (!NabuMenu_Boot(path))
        return false;
    natLeave();
    return true;
}

static void natNetClear(const char *path)
{
    const char *kind = path != NULL ? NabuMenu_NetInfo(path, NAPP_NET_KIND) : NULL;
    const char *dot  = path != NULL ? strrchr(path, '.') : NULL;
    bool        two  = path != NULL && strncasecmp(path, "hcca/msx2/", 10) == 0;
    if (kind != NULL && strcmp(kind, "msx2") == 0)
        NabuNet_Clear(dot != NULL && (strcasecmp(dot, ".dsk") == 0 || strcasecmp(dot, ".mxd") == 0) ? NNET_MSX2_DISK : NNET_MSX2);
    else
        NabuNet_Clear(two ? NNET_MSX2 : NNET_ANY);      // (A zip in msx2/.)
}

void NabuNative_Start(t_Z80CPU *cpu, const char *path)
{
    natCpu   = cpu;
    natState = NS_LOAD;
    natErr   = NULL;
    natLeaving = false;
    natCards   = false;
    natWasReset = false;
    snprintf(natPath, sizeof(natPath), "%s", path);     // Before the PSRAM it is in is used.
    const char *file = path + strlen(path) + 1;         // A plugin's file after it ("" = none).
    snprintf(natFile, sizeof(natFile), "%s", strlen(path) < NAPP_PATH_LEN && strnlen(file, NAPP_PATH_LEN) < NAPP_PATH_LEN ? file : "");
    natMem    = NNAT_MEM(cpu);
    natMemEnd = natMem + (size_t)NNAT_BANKS * MEMORY_PAGE_SIZE - NAT_SCRATCH;
    natDirBuf = (char *)natMemEnd;
    if (NabuNet_Base() != NULL && NabuNet_Base() < natMemEnd)
        natMemEnd = NabuNet_Base();                     // Below what was fetched for it.
    natData    = NULL;                                  // A zip's game (NabuNative_SetFile): its memory not the program's.
    natDataLen = 0;
    if (natPendData != NULL && natFile[0] != '\0' && natPendData >= natMem && natPendData + natPendLen <= natMemEnd)
    {
        natData    = natPendData;
        natDataLen = natPendLen;
        natMemEnd  = natPendData;
    }
    natPendData = NULL;
    natPendLen  = 0;
#ifdef NABU_HOST
    natLines = 0;
#endif
    natT0 = time_us_64();
    natMicrosLast = 0;

    memset(&natApi, 0, sizeof(natApi));
    natApi.abi       = NAPP_ABI;
    natApi.size      = sizeof(natApi);
    natApi.idle      = natIdle;
    natApi.millis    = natMillis;
    natApi.micros    = natMicros;
    natApi.log       = natLog;
    natApi.in        = natIn;
    natApi.out       = natOut;
    natApi.key       = natKey;
    natApi.joy       = NabuConsole_Joy;
    natApi.sdList    = natSdList;
    natApi.sdSize    = natSdSize;
    natApi.sdRead    = natSdRead;
    natApi.sdWrite   = natSdWrite;
    natApi.sdWriteAt = natSdWriteAt;
    natApi.font      = NabuMenu_Font();
    uint8_t cols = 40;
    int8_t  wide = 0;
    uint8_t vdp  = 0;
    NabuMenu_Screen(&cols, &wide, &vdp);
    natApi.vdp       = wide == 1 ? ((vdp == NF18_PICO || vdp == NF18_PICO_PRO) ? NAPP_VDP_PICO9918 : NAPP_VDP_F18A) : NAPP_VDP_TMS;
    if (wide == 1)
        f18Restore = true;                              // Its own VDP writes: the menu puts the F18A back after it.
    natApi.cols      = cols == 80 && wide == 1 ? 80 : 40;
    natApi.path      = natPath;
    natApi.file      = natFile;
    natApi.fileData  = natData;
    natApi.fileSize  = natDataLen;
    natApi.boot      = natBoot;
    natApi.opens     = NabuMenu_Opens;
    natApi.helpAsked = NabuConsole_HelpAsked;
    NabuMenu_NapInfo(&natApi.bootErr, &natApi.menuFlags);
    natApi.time      = natTime;
    natApi.timerStart = natTimerStart;
    natApi.timerStop = natTimerStop;
    natApi.lock      = natLock;
    natApi.unlock    = natUnlock;
    natApi.irq       = natIrq;
    natApi.sym       = natSym;
    natApi.core0     = natCore0;
    natApi.hccaOpen  = natHccaOpen;
    natApi.hccaClose = natHccaClose;
    natApi.hccaRead  = natHccaRead;
    natApi.hccaWrite = natHccaWrite;
    natApi.hccaAvail = natHccaAvail;
    natApi.hccaRoom  = natHccaRoom;
    natApi.hccaLost  = natHccaLost;
    natApi.leave     = natLeave;
    natApi.netClear  = natNetClear;
    natApi.netAdd    = NabuNet_Add;
    natApi.netRoom   = NabuNet_Room;
    natApi.netPlugin = NabuNative_AddPlugin;
    natApi.netInfo   = NabuMenu_NetInfo;
    natApi.netPos    = NabuNet_Pos();
    natPsgLatch      = 0xFF;
    natPsgSel[0]     = natPsgSel[1] = 0xFF;
    natApi.startDir  = NabuMenu_StartDir();

    const char *shown = natFile[0] != '\0' ? natFile : natPath;
    const char *slash = strrchr(shown, '/');
    NabuNative_Text(cpu, "Loading", slash != NULL ? slash + 1 : shown);
    natVdp(0xD0, true);                                 // The display on.
    natVdp(0x81, true);
}

void NabuNative_Stop(t_Z80CPU *cpu)
{
    (void)cpu;
#ifdef NABU_HOST
    if (natAppFiber != NULL)
    {
        DeleteFiber(natAppFiber);
        natAppFiber = NULL;
    }
#endif
    natState = NS_OFF;
}

#ifdef NABU_HOST
// A save state is loaded: the program that runs is gone, and one in the state cannot go on (its stack is not in it):
// back to the menu. before: the section is still as it was.
void NabuHost_NativeState(bool before)
{
    if (before)
    {
        if (natAppFiber != NULL)
            DeleteFiber(natAppFiber);
        natAppFiber = NULL;
        return;
    }
    natAppFiber = natMainFiber = NULL;                  // Another run's, maybe.
    if (natState == NS_OFF)
        return;
    natState = NS_DONE;
    NabuHost_Log("NabuNative: a save state does not hold a running .nap, back to the menu");
    picoz80fw_menu_return();
}
#endif

// What it was doing, or its end.
static void natEnd(int code)
{
    char text[48];
    natUndo();
    natState = NS_DONE;
    snprintf(text, sizeof(text), "NabuNative: ended (%d)", code);
    debugf("%s\r\n", text);
    if (natWasReset)                                    // Not its own end: menu.nap comes again.
    {
        natWasReset = false;
#ifdef NABU_HOST
        NabuHost_Log("NabuNative: the NABU was reset");
        picoz80fw_menu_return();
#else
        debugf("NabuNative: the NABU was reset\r\n");
        natCpu->forceReset = true;                      // Core 1's loop: the button may be up again by now.
#endif
        return;
    }
    NabuMenu_Return(natCpu);
}

static void natFailed(void)
{
    debugf("NabuNative: %s\r\n", natErr);
    NabuNative_Text(natCpu, natErr, "Press a key for the menu");
    natVdp(0xD0, true);
    natVdp(0x81, true);
    natState = NS_DONE + 1;                             // Until a key.
}

void NabuNative_Line(t_Z80CPU *cpu)
{
    if (natState == NS_OFF || natCpu != cpu)
        return;
    if (natState == NS_DONE + 1)
    {
        NabuConsole_Idle(cpu);
        if (NabuConsole_ExitAsked() || NabuConsole_Key() >= 0)
            natEnd(0);
        return;
    }
    if (natState == NS_LOAD)
    {
        natErr = natLoad();
        if (natErr != NULL)
        {
            natFailed();
            return;
        }
        natState = NS_RUN;
        natT0 = time_us_64();                           // Its clock from now: here, a scan line's time in MAME.
        natMicrosLast = 0;
#ifdef NABU_HOST
        natAppEnded = false;
        if (natMainFiber == NULL)
            natMainFiber = ConvertThreadToFiber(NULL);
        if (natMainFiber == NULL)
            natMainFiber = GetCurrentFiber();
        natAppFiber = CreateFiber(1 << 20, natFiber, NULL);
        if (natAppFiber == NULL)
        {
            natErr = "No fiber";
            natFailed();
            return;
        }
#else
        int code = 0;
        {
            uint8_t *top = natApi.inSram ? __plugin_end : __plugin_sega + NAT_STACK;
            code = natCall(natMain, &natApi, (void *)((uintptr_t)top & ~7u));
        }
        natEnd(code);
        return;
#endif
    }
#ifdef NABU_HOST
    if (natState == NS_RUN)
    {
        natLines++;
        natTimerPump();
        SwitchToFiber(natAppFiber);
        if (natAppEnded || natLeaving)
        {
            DeleteFiber(natAppFiber);
            natAppFiber = NULL;
            natEnd(0);
        }
    }
#endif
}

#ifndef NABU_HOST
void NabuNative_Run(t_Z80CPU *cpu)
{
    NabuNative_Line(cpu);
}
#endif

// ---------------------------------------------------------------------------
// The SD card for Z80 programs (a .nabu booted from the card, or any other): ports 30h and 31h, the menu's, once it
// has gone (NabuNative.h has the commands). Until the program says hello they reach the bus as before.
// ---------------------------------------------------------------------------
static struct
{
    bool     on;
    uint8_t  last[3];                                   // The last bytes to 31h while it is off: "NSD" before HELLO.
    uint8_t *args;                                      // PSRAM, NSD_ARGS.
    uint16_t argLen;
    uint8_t *out;                                       // PSRAM, NSD_STREAM.
    uint16_t outLen, outPos;
    uint8_t  status;
} nsd;

void NabuNative_SdReset(void)
{
    nsd.on     = false;
    nsd.argLen = nsd.outLen = nsd.outPos = 0;
    nsd.status = NMENU_ST_OK;
    memset(nsd.last, 0, sizeof(nsd.last));
}

static void nsdPut(const void *p, uint32_t n)
{
    if (n > (uint32_t)(NSD_STREAM - nsd.outLen))
        n = NSD_STREAM - nsd.outLen;
    memcpy(nsd.out + nsd.outLen, p, n);
    nsd.outLen += (uint16_t)n;
}

static void nsdPut32(uint32_t v)
{
    uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    nsdPut(b, 4);
}

static uint32_t nsdLe(const uint8_t *p, int n)
{
    uint32_t v = 0;
    while (n-- > 0)
        v = (v << 8) | p[n];
    return v;
}

// The path at args[at], zero terminated, under the menu's folder: into full. Where its end is: *next.
static bool nsdPath(uint16_t at, char *full, uint16_t *next)
{
    const char *p   = (const char *)nsd.args + at;
    size_t      max = at < nsd.argLen ? nsd.argLen - at : 0;
    size_t      len = strnlen(p, max);
    if (len == max)
        return false;                                   // No end.
    *next = (uint16_t)(at + len + 1);
    while (*p == '/' || *p == '\\')
        p++;
    char rel[NAPP_PATH_LEN];
    if (strlen(p) >= sizeof(rel))
        return false;
    for (size_t i = 0;; i++)
    {
        rel[i] = p[i] == '\\' ? '/' : p[i];
        if (p[i] == 0)
            break;
    }
    for (char *c = rel; *c != 0;)                       // No ".." to get out of it, nor "." or ':'.
    {
        char *e = strchr(c, '/');
        size_t n = e != NULL ? (size_t)(e - c) : strlen(c);
        if ((n == 2 && c[0] == '.' && c[1] == '.') || (n == 1 && c[0] == '.') || memchr(c, ':', n) != NULL)
            return false;
        c += n + (e != NULL);
    }
    size_t l = strlen(rel);
    while (l > 0 && rel[l - 1] == '/')
        rel[--l] = 0;
    const char *start = NabuMenu_StartDir();
    int n = snprintf(full, MAX_IC_FILENAME_LEN, "%s%s%s", start, start[0] != 0 && rel[0] != 0 ? "/" : "", rel);
    return n > 0 && n < MAX_IC_FILENAME_LEN;
}

static bool nsdRun(uint8_t cmd)
{
    static char path[MAX_IC_FILENAME_LEN] NAT_PSRAM;
    uint16_t    at = 0;
    switch (cmd)
    {
        case NNSD_SIZE:
        {
            uint32_t size = 0;
            bool     dir  = false;
            if (!nsdPath(0, path, &at) || !natSdSize(path, &size, &dir))
                return false;
            nsdPut32(size);
            uint8_t d = dir;
            nsdPut(&d, 1);
            return true;
        }
        case NNSD_READ:
        {
            if (nsd.argLen < 6)
                return false;
            uint32_t off = nsdLe(nsd.args, 4), len = nsdLe(nsd.args + 4, 2);
            if (len > NSD_MAXDATA || !nsdPath(6, path, &at))
                return false;
            int got = natSdRead(path, off, nsd.out + 2, len);
            if (got < 0)
                return false;
            nsd.out[0] = (uint8_t)got;
            nsd.out[1] = (uint8_t)(got >> 8);
            nsd.outLen = (uint16_t)(2 + got);
            return true;
        }
        case NNSD_WRITE:
            if (!nsdPath(0, path, &at))
                return false;
            return natSdWrite(path, nsd.args + at, nsd.argLen - at);
        case NNSD_WRITEAT:
            if (nsd.argLen < 4 || !nsdPath(4, path, &at))
                return false;
            return natSdWriteAt(path, nsdLe(nsd.args, 4), nsd.args + at, nsd.argLen - at);
        case NNSD_LIST:
        {
            static t_NappDirEnt ent[16] NAT_PSRAM;
            if (nsd.argLen < 3 || !nsdPath(3, path, &at))
                return false;
            int max = nsd.args[2] == 0 || nsd.args[2] > 16 ? 16 : nsd.args[2];
            int n   = natSdList(path, nsdLe(nsd.args, 2), ent, max);
            if (n < 0)
                return false;
            uint8_t c = (uint8_t)n;
            nsdPut(&c, 1);
            for (int i = 0; i < n; i++)
            {
                uint8_t d = ent[i].isDir, l = (uint8_t)strlen(ent[i].name);
                nsdPut(&d, 1);
                nsdPut32(ent[i].size);
                nsdPut(&l, 1);
                nsdPut(ent[i].name, l);
            }
            return true;
        }
        case NNSD_WHERE:
        {
            const char *start = NabuMenu_StartDir(), *booted = NabuMenu_Booted();
            size_t      sl    = strlen(start);
            if (strncmp(booted, start, sl) == 0 && (booted[sl] == '/' || sl == 0))
                booted += sl + (sl != 0);               // As the other commands take it.
            else
                booted = "";
            nsdPut(start, strlen(start) + 1);
            nsdPut(booted, strlen(booted) + 1);
            return true;
        }
        case NNSD_BYE:
            nsd.on = false;
            return true;
    }
    return false;
}

bool NabuNative_SdIO(t_Z80CPU *cpu, bool read, uint8_t port, uint8_t data, uint8_t *result)
{
    if (!nsd.on)
    {
        if (read)
            return false;
        if (port == NMENU_IO_DATA)
        {
            nsd.last[0] = nsd.last[1];
            nsd.last[1] = nsd.last[2];
            nsd.last[2] = data;
            return false;
        }
        if (data != NNSD_HELLO || memcmp(nsd.last, "NSD", 3) != 0)
            return false;
    }
    natCpu    = cpu;
    natDirBuf = (char *)NNAT_MEM(cpu) + (size_t)NNAT_BANKS * MEMORY_PAGE_SIZE - NAT_SCRATCH;
    nsd.args  = (uint8_t *)natDirBuf + NAT_DIRBUF + 7;
    nsd.out   = nsd.args + NSD_ARGS;

    if (read)
    {
        if (port == NMENU_IO_CMD)
            *result = nsd.status;
        else
            *result = nsd.outPos < nsd.outLen ? nsd.out[nsd.outPos++] : 0;
        return true;
    }
    if (port == NMENU_IO_DATA)
    {
        if (nsd.argLen < NSD_ARGS)
            nsd.args[nsd.argLen++] = data;
        return true;
    }
    nsd.outLen = nsd.outPos = 0;
    if (data == NNSD_HELLO)
    {
        static const uint8_t hello[6] = { 'N', 'S', 'D', NNSD_VERSION, (uint8_t)NSD_MAXDATA, (uint8_t)(NSD_MAXDATA >> 8) };
        nsd.on = true;
        nsdPut(hello, sizeof(hello));
        nsd.status = NMENU_ST_OK;
        debugf("NabuNative: SD card port API on\r\n");
    }
    else
        nsd.status = nsdRun(data) ? NMENU_ST_OK : NMENU_ST_ERR;
    nsd.argLen = 0;
    return true;
}
