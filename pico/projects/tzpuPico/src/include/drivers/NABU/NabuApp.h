/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuApp.h
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - native RP2350 programs (.rp2): the file's header and what the firmware gives them.
//                  The same file is in the SDK (sdk/napp.h includes it): keep the two the same.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUAPP_H
#define NABUAPP_H

#include <stdint.h>
#include <stdbool.h>

// A .nap file:
//   t_NappHeader
//   its manifest, if hdrSize is over sizeof(t_NappHeader): text, "key=value" lines, zero terminated, at most
//   NAPP_MANIFEST_MAX bytes. The menu reads it from the programs in <menu folder>/plugins/ (NabuNative_Scan):
//     version=1.0                  shown with the name
//     ext=.do .po                  files it opens, wherever they are
//     folder=apple2 appleiie       folders whose files it opens (any of the path's folders, any case) ...
//     folderext=.dsk .zip          ... with these endings; none = every file in them
//     name=logdir resource.map     files of these names (firmware 0.239 on)
//     kind=agi galaga              what the firmware's own menu takes a file to be (NabuNative_Kinds: the menu's
//                                  kinds, e.g. galaga and gauntlet for zips it found to be them; firmware 0.239 on)
//   It is started with t_NappApi.file the file chosen. Plugins are asked before the firmware's own kinds.
//   the image: code and data, linked at address 0, loaded anywhere 4-aligned
//   relocCount uint32_t: offsets in the image of 32-bit words that get the load address added
// After the image come bssSize zero bytes.
//   With NAPP_F_FAR (abi 3, firmware 0.239 on): a second part, "far", in PSRAM (as the firmware's code in flash: the
//   image is then its SRAM part, __func_in_RAM code, data and bss). After the table: farSize, farBssSize (uint32_t),
//   then the far image, linked at NAPP_FAR_BASE; its bss follows it. A table entry's bit 0: the word is the far
//   part's address (NAPP_FAR_BASE taken off, where it went added); bit 1: the word is in the far image. The program runs on Core 1 in place of the Z80, on its own stack
// (the firmware's), Thumb code for the Cortex-M33, the soft float ABI (its FPU may be used: -mfloat-abi=softfp).
// It has the RP2350 to itself: anything the firmware does not give it, it may do (its registers, the firmware's own
// functions by sym()), as long as it undoes it; what it got here (timers, interrupts) the firmware undoes.
#define NAPP_MAGIC          0x3150414Eu     // "NAP1"
#define NAPP_ABI            3               // Bumped when t_NappApi or the file changes in a way old ones would notice
                                            // (3: NAPP_F_FAR). Files are written with the lowest they need.
#define NAPP_FAR_BASE       0x10000000u     // Where the far part is linked.
#define NAPP_NAME_LEN       32
#define NAPP_MANIFEST_MAX   448             // The header and it in 512 bytes.

typedef struct
{
    uint32_t    magic;                      // NAPP_MAGIC
    uint16_t    abi;                        // NAPP_ABI it was built for. Older ones run; newer ones do not.
    uint16_t    hdrSize;                    // sizeof(t_NappHeader) and the manifest: the image follows.
    uint32_t    imageSize;                  // Bytes, a multiple of 4.
    uint32_t    bssSize;                    // Bytes, zeroed after the image.
    uint32_t    entry;                      // Offset of napp_main in the image, bit 0 set (Thumb).
    uint32_t    relocCount;                 // Words in the relocation table.
    uint32_t    flags;                      // NAPP_F_x.
    uint32_t    crc;                        // CRC-32 of the image and the table (0 = not checked).
    char        name[NAPP_NAME_LEN];        // What it is, zero terminated: shown while it loads.
} t_NappHeader;

#define NAPP_F_PSRAM        1               // Load it in PSRAM even if it fits in SRAM.
#define NAPP_F_FAR          2               // It has a far part (abi 3).

// A file or folder, as napp_api.sdList gives them.
#define NAPP_PATH_LEN       256
#define NAPP_ENT_NAME       104
typedef struct
{
    uint32_t    size;                       // Bytes; 0 for a folder.
    uint8_t     isDir;
    char        name[NAPP_ENT_NAME];
} t_NappDirEnt;

// Screen kinds, t_NappApi.vdp.
enum { NAPP_VDP_TMS = 0, NAPP_VDP_F18A, NAPP_VDP_PICO9918 };

typedef struct t_NappApi
{
    uint16_t    abi;                        // NAPP_ABI of the firmware.
    uint16_t    size;                       // sizeof(t_NappApi): newer firmware adds at the end.

    // Time. idle() reads the keyboard and lets the firmware's other work happen: call it in every loop that waits.
    // The TV/NABU key leaves the program from inside it (or key()): nothing after that call runs. Not once the
    // program has called helpAsked() (firmware 0.25 on): TV/NABU is then its menu.
    void        (*idle)(void);
    uint32_t    (*millis)(void);
    uint64_t    (*micros)(void);
    void        (*log)(const char *text);   // To the debug serial port (and the host build's log).

    // The NABU's own I/O ports: the VDP (A0h, A1h), the PSG (40h, 41h), the HCCA (80h), the keyboard (90h, 91h),
    // the control register (00h). Each is a real bus cycle, about a microsecond.
    uint8_t     (*in)(uint16_t port);
    void        (*out)(uint16_t port, uint8_t value);

    // The NABU keyboard: a key's code as the keyboard sends it (ASCII, E0h-E7h the arrows and >>> <<< NO YES
    // pressed, F0h-F7h released, 1Bh ESC), -1 if none waits.
    int         (*key)(void);

    // The SD card, paths from its root ("nabu/games/x.nabu"), '/' between folders. Core 0 does them: each call
    // waits for it. sdList: the entries of a folder from index start, at most max; the count, -1 if it cannot be
    // read. Unsorted, "." and ".." not among them. A card without paging gives the first ones again for a start
    // past them (napp_dir() in the SDK checks). sdSize: true if it is there. sdRead: the bytes read, -1 failed.
    // sdWrite: a new file (or an old one replaced), folders on the way made. sdWriteAt: bytes at offset at, at
    // most the size (that is, it appends at the end).
    int         (*sdList)(const char *dir, uint32_t start, t_NappDirEnt *out, int max);
    bool        (*sdSize)(const char *path, uint32_t *size, bool *isDir);
    int         (*sdRead)(const char *path, uint32_t at, void *buf, uint32_t len);
    bool        (*sdWrite)(const char *path, const void *buf, uint32_t len);
    bool        (*sdWriteAt)(const char *path, uint32_t at, const void *buf, uint32_t len);

    // Memory the program may use as it likes: PSRAM, cached. Its heap is up to it.
    uint8_t     *mem;
    uint32_t    memLen;

    // The screen as the menu found it.
    const uint8_t *font;                    // 256 characters of 8 bytes (the menu's font, bit 7 the left).
    uint8_t     vdp;                        // NAPP_VDP_x.
    uint8_t     cols;                       // 40, or 80 if menu.cfg says so and the VDP can.
    uint8_t     reserved[2];

    const char  *path;                      // The .nap itself.
    const char  *startDir;                  // The menu's folder ("" = the card's root).
    bool        inSram;                     // It was loaded in SRAM (else PSRAM).
    // Added later: look at size before calling (the SDK's joy_get does). Joystick n (0 or 1) as it is now:
    // NAPP_JOY_x. key() still gives its bytes as the keyboard sends them (80h-83h which, A0h-BFh the bits).
    uint8_t     (*joy)(int n);
    const char  *file;                      // ABI 2: the file it was started for (a plugin's), "" = none.
    // Added later (look at size): the time, seconds since 1970 (UTC), as the ESP32 has it; synced: from the
    // network (else its own clock since power on). False: none.
    bool        (*time)(uint64_t *epoch, bool *synced);

    // Added later (look at size: NAPP_HAS). Interrupts, on Core 1, where the program runs.
    // timerStart: fn(ctx) hz times a second (1-200000), in an interrupt, from now: its number, -1 if none is free
    // (NAPP_TIMERS). Keep it short; from SRAM if it can be (inSram). In it: in, out, micros, and what it shares with
    // the program, between lock() and unlock() there. The host build calls it between the program's scan lines.
    // in() and out() are each whole, whatever interrupts: an interrupt may use them (the PSG's register select is
    // kept for each side). The VDP's two-byte accesses are not: leave the VDP to one side.
    int         (*timerStart)(uint32_t hz, void (*fn)(void *ctx), void *ctx);
    void        (*timerStop)(int timer);
    uint32_t    (*lock)(void);              // Interrupts off; unlock(what lock gave) puts them back as they were.
    void        (*unlock)(uint32_t saved);
    // irq: handler for the RP2350's interrupt irq (its number, as hardware/irq.h has them), enabled on Core 1;
    // NULL: as it was. False: not one a program can have (in use, or the host build, which has none).
    bool        (*irq)(int irq, void (*handler)(void));   // Timer 1's alarms 1-3 too (firmware 0.239 on), if
                                            // timerStart() has not got it: the alarm is then the program's.
    // sym: the firmware's own functions and data, by their name in its source (NabuNative.c's natExports lists them):
    // NULL if not there. "cpu" is a t_Z80CPU **, for the ones that take it. They are the firmware's as it is: a
    // program that uses one should check it is there. ESP_ ones are Core 0's: call them in core0().
    void       *(*sym)(const char *name);
    // core0: fn(ctx) on Core 0 (the ESP32's side: the SD card, the network, the clock), waiting for it. False: it
    // did not get there.
    bool        (*core0)(void (*fn)(void *ctx), void *ctx);

    // Added later (look at size). The HCCA (the network adapter's port), any program's: hccaOpen() and the firmware
    // moves its bytes as they come, in an interrupt (the NABU's /INT), into buffers of 8K in and 2K out; the host
    // build each scan line. Then PSG register 14 (the interrupts the encoder tells of) and the port directions in
    // register 7 are the firmware's (what the program writes there is changed). hccaRead: what came, at most max,
    // 0 none. hccaWrite: queued, at most hccaRoom(). hccaLost: bytes that came with the buffer full. Closed when the
    // program ends. Without it, in() and out() reach the HCCA (80h) and the encoder (PSG port B) as before.
    bool        (*hccaOpen)(void);
    void        (*hccaClose)(void);
    int         (*hccaRead)(void *buf, int max);
    int         (*hccaWrite)(const void *buf, int len);
    int         (*hccaAvail)(void);
    int         (*hccaRoom)(void);
    uint32_t    (*hccaLost)(void);

    // Added later (look at size): the program ends here, from anywhere (as the TV/NABU key in idle()).
    void        (*leave)(void);

    // Added later (look at size; firmware 0.244 on): file's bytes, when they are not on the card as they are: a
    // game in a zip, unpacked by the firmware at the top of the PSRAM, after mem + memLen (NULL: none, read the
    // file). file is then the zip's name with the game's ending ("nabu/snes/Zelda.sfc" for Zelda.zip), so a save
    // named after it is the firmware's driver's; sdSize() and sdRead() of file give these bytes. The program may
    // use them in place, and change them.
    uint8_t     *fileData;
    uint32_t    fileSize;

    // Added later (look at size; firmware 0.247 on). boot: the program ends and the firmware boots path as if the
    // menu had chosen it: a file (from the card's root, as sdRead's), or "*hcca" the network adapter, "*rom" the
    // ROM on the motherboard, "*floppy" "*harddisk" "*romwbw" the physical ones, "*saver" the screensaver as menu.cfg has it,
    // "*last" the last choice, "*builtin" the firmware's own menu (once). False: not taken (too long), it goes on.
    // After it, the menu again: menu.nap (NMENU_NAP_FILE in the menu's folder) if there is one, with bootErr if what
    // it asked for could not be booted.
    bool        (*boot)(const char *path);
    // What opens path: NULL nothing (the menu does not list it); "nabu" (.nabu, .pak), "ipl" (a NABU IPL ROM), "msx",
    // "disk", "basic", "nap" (a program), a kind as plugins' manifests name them ("nes", "snes", "galaga", ...: the
    // firmware's own driver), or the plugin (its .nap's path) that would.
    const char *(*opens)(const char *path);
    const char  *bootErr;                   // Why the boot() before this start could not be ("" = not so).
    uint8_t     menuFlags;                  // NAPP_MENU_x.
    uint8_t     reserved2[3];

    // Added later (look at size; firmware 0.249 on): TV/NABU was pressed: the program's menu, help and settings
    // (napp_help() in the SDK). True once for each. A program that calls it has TV/NABU as its menu key from then
    // on (firmware 0.25 on; 0.249: SYM then TV/NABU), and leaves by itself (a Quit in its menu): TV/NABU no
    // longer ends it.
    bool        (*helpAsked)(void);

    // Added later (look at size; firmware 0.268 on): files that are not on the card, for the firmware's own Network
    // files (napp/net). They are in PSRAM at paths "hcca/...", where sdRead() and everything else finds them, until a
    // file of the card is booted; what a game saves next to one goes to hcca/ on the card, if there is one.
    // netClear: none, and room for what path is (the MSX2 needs some of the memory). netAdd: room for one of size
    // bytes: write them there. NULL: no room. "hcca/sys/<name>": a system ROM, found by its name in any folder.
    // netRoom: what is left. netPlugin: a .nap that could be fetched, by its first bytes (its header and manifest):
    // opens() then knows it. netInfo: NAPP_NET_x of path. netPos: 256 bytes of the program's, kept over a reset.
    void        (*netClear)(const char *path);
    uint8_t    *(*netAdd)(const char *path, uint32_t size);
    uint32_t    (*netRoom)(void);
    bool        (*netPlugin)(const char *path, const void *head, int len);
    const char *(*netInfo)(const char *path, int what);
    char        *netPos;
} t_NappApi;

#define NAPP_NET_KIND       0               // What the firmware takes it to be ("nes", "msx2", "nabu" ...), NULL: nothing.
#define NAPP_NET_NEEDS      1               // The .nap it has no plugin for and needs ("nes"), NULL: none.
#define NAPP_NET_WHY        2               // Why it cannot be shown here (no F18A), NULL: it can.
#define NAPP_NET_ZIP        3               // A zip that was fetched: the plugin of what is in it (its path), NULL: the
                                            // firmware opens it, or says why not.

#define NAPP_MENU_NAP           0x01        // It was started as the menu (menu.nap): its end, but by boot(), is the
                                            // firmware's menu's (until power off).
#define NAPP_MENU_SAVER_NEXT    0x02        // The screensaver before it ended by its time ("All"): "*saver" now.

#define NAPP_TIMERS         3               // Timer 1's alarms 1-3.
// Is f in what the firmware gave (it is newer than the program needs)?
#define NAPP_HAS(api, f)    ((api)->size >= (uint16_t)((uintptr_t)&((t_NappApi *)0)->f + sizeof((api)->f)) && (api)->f != NULL)

#define NAPP_JOY_LEFT       0x01
#define NAPP_JOY_DOWN       0x02
#define NAPP_JOY_RIGHT      0x04
#define NAPP_JOY_UP         0x08
#define NAPP_JOY_FIRE       0x10

// What a program has: int napp_main(const t_NappApi *api). Its return is the end of it: back to the menu.
typedef int (*t_NappMain)(const t_NappApi *api);

#endif
