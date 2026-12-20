// hello.c - the smallest useful native program: what it was given, the menu's folder, the keys pressed.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "napp.h"

static t_NappDirEnt ent[18];

NAPP_MAIN
{
    napp_init(api);
    con_init(0);
    con_printf("Hello from the RP2350!\n\n");
    con_printf("Firmware API %u, %u columns, %s\n", api->abi, con_cols(),
               api->vdp == NAPP_VDP_TMS ? "TMS9918A" : api->vdp == NAPP_VDP_F18A ? "F18A" : "PICO9918");
    con_printf("Running from %s\n", api->inSram ? "SRAM" : "PSRAM");
    con_printf("Free memory: %u K\n", (unsigned)(api->memLen / 1024));
    con_printf("Me: %s\n\n", api->path);

    int n = napp_dir(api->startDir, ent, 18);
    con_printf("/%s: %d entries\n", api->startDir, n);
    for (int i = 0; i < n && i < 12; i++)
        con_printf(" %s%s\n", ent[i].name, ent[i].isDir ? "/" : "");
    con_at(0, 23);
    con_printf("Keys show here. Q: back to the menu");
    con_show();

    uint32_t t0 = api->millis();
    for (;;)
    {
        int k = key_get();
        if (k == 'q' || k == 'Q')
            return 0;
        con_at(0, 22);
        if (k != 0)
            con_printf("Key %03X  ", k);
        con_at(30, 22);
        con_printf("%5u s", (unsigned)((api->millis() - t0) / 1000));
        con_show();
    }
}
