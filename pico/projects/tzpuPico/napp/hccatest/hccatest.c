// hccatest.c - the firmware's HCCA for programs (hcca_*): the network adapter's hello (83h: 10h 06h E4h) twenty times
// in one write, the answers read as they come, while a timer interrupt writes the PSG (its register select is kept
// apart from the program's). Logs what it found (mame/test.py t_napp_hcca).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "napp.h"

static volatile uint32_t beeps;
static void onTimer(void *ctx)                          // The PSG from an interrupt: channel C's volume.
{
    (void)ctx;
    napp->out(0x41, 10);
    napp->out(0x40, (uint8_t)(beeps++ & 1));
}

NAPP_MAIN
{
    napp_init(api);
    char line[100];
    bool open = hcca_open();
    int  t = napp_timer(4000, onTimer, NULL);
    uint8_t hello[20], got[80];
    memset(hello, 0x83, sizeof(hello));
    int put = hcca_write(hello, sizeof(hello)), n = 0;
    uint32_t t0 = napp->millis();
    while ((n < 60 || napp->millis() - t0 < 500) && napp->millis() - t0 < 3000)
    {
        n += hcca_read(got + n, (int)sizeof(got) - n);
        napp->out(0x41, 8);                             // The program's PSG writes meanwhile: channel A's volume.
        napp->out(0x40, 3);
        napp->idle();
    }
    int good = 0;
    for (int i = 0; i + 2 < n; i += 3)
        good += got[i] == 0x10 && got[i + 1] == 0x06 && got[i + 2] == 0xE4;
    napp_timer_stop(t);
    snprintf(line, sizeof(line), "hccatest: open %d put %d got %d answers %d lost %u timer %s", open, put, n, good,
             (unsigned)(NAPP_HAS(napp, hccaLost) ? napp->hccaLost() : 0), beeps > 100 ? "yes" : "no");
    napp->log(line);
    return 0;
}
