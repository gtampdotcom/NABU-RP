// irqtest.c - what t_NappApi gives a program beyond the SDK's screen and files: timer interrupts, interrupts off,
// another interrupt, the firmware's functions by name, Core 0. It logs what it finds (mame/test.py t_napp_irq) and
// ends with a timer still running: the firmware stops it.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "napp.h"

static volatile uint32_t ticksA, ticksB;
static void onA(void *ctx) { (void)ctx; ticksA++; }
static void onB(void *ctx) { ++*(volatile uint32_t *)ctx; }

typedef struct { bool (*fn)(uint64_t *, bool *); uint64_t epoch; bool synced, ok; } t_Time;
static void onCore0(void *ctx)
{
    t_Time *t = ctx;
    t->ok = t->fn(&t->epoch, &t->synced);
}

static void say(const char *fmt, ...)
{
    char    line[120];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    napp->log(line);
    con_puts(line);
    con_puts("\n");
    con_show();
}

static void wait(uint32_t ms)
{
    uint32_t t0 = napp->millis();
    while (napp->millis() - t0 < ms)
        napp->idle();
}

NAPP_MAIN
{
    napp_init(api);
    con_init(0);
    int a = napp_timer(1000, onA, NULL), b = napp_timer(8000, onB, (void *)&ticksB), c = napp_timer(50, onA, NULL);
    int d = napp_timer(100, onA, NULL);                 // A fourth: none left.
    say("irqtest: timers %d %d %d %d", a, b, c, d);
    napp_timer_stop(c);
    uint32_t t0 = napp->millis(), a0 = ticksA, b0 = ticksB;
    wait(1000);
    uint32_t ms = napp->millis() - t0, na = ticksA - a0, nb = ticksB - b0;
    say("irqtest: in %lu ms A %lu B %lu", (unsigned long)ms, (unsigned long)na, (unsigned long)nb);
    napp_timer_stop(a);
    uint32_t s = napp_lock(), held = ticksA;
    napp_unlock(s);
    wait(100);
    say("irqtest: A stopped %s", ticksA == held ? "yes" : "no");

    void *f = napp_sym("ESP_getTime");
    t_Time t = { (bool (*)(uint64_t *, bool *))f, 0, false, false };
    bool ran = f != NULL && napp_core0(onCore0, &t);
    say("irqtest: sym %s cpu %s none %s core0 %s time %s", f != NULL ? "yes" : "no", napp_sym("cpu") != NULL ? "yes" : "no",
        napp_sym("no such thing") == NULL ? "null" : "?", ran ? "yes" : "no", t.ok && t.epoch > 1700000000ull ? "yes" : "no");
    say("irqtest: irq %s", napp_irq(40, NULL) ? "yes" : "no");
    say("irqtest: done, B still running");
    wait(300);
    return 0;
}
