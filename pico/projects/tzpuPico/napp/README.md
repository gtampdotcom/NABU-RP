# Native RP2350 programs for the NABU picoZ80 (`.nap`)

A `.nap` file on the SD card is a program for the picoZ80's own processor (the RP2350's Cortex-M33 at up to
300 MHz). It runs in place of the Z80. The boot menu lists `.nap` files and starts them like any other file. They
need firmware v0.2 or later.

While one runs, the Z80 is halted. The program gets the NABU's I/O ports (VDP, PSG, HCCA, keyboard), the SD card
and several megabytes of memory. When it returns, or when the TV/NABU key is pressed, the menu comes back.

## Building

You need the Arm GNU Toolchain (`arm-none-eabi-gcc`) and `python3`. From this folder:

    ARMBIN=/path/to/arm/bin bash build.sh myprog "My Program" myprog/myprog.c [more.c ...] [-psram]

The result is `build/myprog/myprog.nap`; copy it anywhere under the menu's folder on the card. The title (up to
31 characters) appears while the program loads. With `-psram` it is always loaded into PSRAM.

The examples:

    bash build.sh hello   "Hello"        hello/hello.c
    bash build.sh filemgr "File Manager" filemgr/filemgr.c
    bash build.sh update  "Plugin Update" update/update.c  # plugins from the network adapter: see below
    bash build.sh apple2e "Apple IIe"    apple2e/apple2e.c     # an emulator: see the top of apple2e.c
    bash build.sh intv    "Intellivision" intv/intv.c          # an emulator, plugin only: see below

The emulators are drivers made into plugins: each folder holds a small `<name>.c` that includes the driver beside it
(`Nabu<...>.c`), a `manifest.txt` and a `cflags.txt`:

    bash build.sh galaga   "Galaga"        galaga/galaga.c       bash build.sh sci   "SCI"            sci/sci.c
    bash build.sh vectrex  "Vectrex"       vectrex/vectrex.c     bash build.sh awe   "Another World"  awe/awe.c
    bash build.sh text     "Text"          text/text.c           bash build.sh video "Video"          video/video.c
    bash build.sh agi      "AGI"           agi/agi.c             bash build.sh doom  "Doom"           doom/doom.c
    bash build.sh gauntlet "Gauntlet"      gauntlet/gauntlet.c   bash build.sh pc    "PC"             pc/pc.c
    bash build.sh c64      "C64"           c64/c64.c             bash build.sh web   "Web"            web/web.c
    bash build.sh ti99     "TI-99/4A"      ti99/ti99.c

(and nes, pce, gb, snes, a26, which were plugins first). Since firmware 0.267 the firmware itself has only the text
viewer of these (`text.nap` in `plugins/` comes first); the others run from `plugins/` alone, and the menu says which
`.nap` a file needs.

For the website (`update/site.py`) a plugin's folder can also have an `about.txt`, lines of `name:`, `type:` (Consoles, Computers,
Arcade, Games or Tools), `short:`, `needs:`, `roms:`, `opens:`, `more:`, then `icon:` and 12 lines of 12 dots (`#` and `.`), and a
`screen.png` of 480 x 400.

## Plugins: opening files from the menu

A `.nap` in the `plugins/` folder of the menu's folder (`nabu/plugins/` usually) can open files. Put a
`manifest.txt` next to the program's first source file and `build.sh` writes it into the header:

    version=0.1
    ext=.do .po .nib                # files it opens, wherever they are
    folder=apple2 appleiie          # folders whose files it opens (any folder of the path, any case) ...
    folderext=.dsk .zip             # ... with these endings (none: every file in them)
    name=logdir resource.map        # files of exactly these names (firmware 0.239 on)
    kind=sci                        # whatever the menu itself takes to be this kind (firmware 0.239 on)

`kind=` hands the plugin what the firmware would have opened with its own driver, found the way the menu finds
it (by folder, ending or content: a zip found to hold an AGI game is `agi`). The kinds: `coleco sg1000 sms gg msx2
nes pce gb snes a2600 vectrex galaga agi sci anotherworld doom web video ti99 gauntlet c64 text pc`.

Each time the menu opens it reads the headers in `plugins/`. Choosing a file a plugin claims starts the plugin
with `api->file` set to that file. Plugins come before the firmware's own drivers, so a plugin can take over a
kind of file; delete it to go back. A plugin's own files (ROMs, settings) go in a folder named after it,
`plugins/<name>/`; the menu never opens files there for a plugin. A `.nap` with no manifest, or one outside
`plugins/`, is a program that the menu starts when you choose it.

A zip holding one game a plugin claims (by its ending, folder or kind) is unpacked by the firmware (0.244 on) at
the top of the PSRAM a program has, above `api->mem + api->memLen`: `api->fileData` and `api->fileSize` are its
bytes, and `api->file` is the zip's name with the game's ending (`nabu/snes/Zelda.sfc` for `Zelda.zip`), so a
save named after it is the one the firmware's own driver uses. `sdSize()` and `sdRead()` of `api->file` give those
bytes too, so a plugin that reads its file from the card works unchanged; `napp_cart.inl` uses them in place.
A program has about 5.5M of PSRAM (`api->mem`, banks 5-92 less the program and the listing buffer), so a 4M SNES
game, zipped or not, leaves the SNES plugin the 290K it needs (it is loaded in SRAM) and more.

## Network files: run or download from the HCCA, with no SD card

`napp/net` is in the firmware itself (main menu, **Network files**), so it needs no card. It browses the network
adapter's file store (RetroNET) with the keys or the joystick. RETURN or fire on a file asks: **Run**, or **Download to
the SD card** (if there is one). `R` and `D` do it at once; `D` on a folder takes all in it. A download goes to the
menu's folder, with the folders it has in the store.

Run fetches the file into memory (up to 4 MB, about 10 KB a second), with what it needs: its plugin from the store's
`plugins` folder if the card has none, and its system ROMs (`coleco.rom`, `994arom.bin`, ...), if the card has not got them, from the file's folder,
those above it, or `bios`. A folder's game (AGI, SCI, Another World, NABU segments) comes with its other files. `.nap`
programs run too. When it ends, or after a reset, the list is back where it was. What a game saves goes to `hcca/` on
the card; with no card it is lost.

After a change of `net.c`, and before the firmware is built:

    bash build.sh net "Network files" net/net.c && python3 mknet.py

## Updating plugins: update.nap

`napp/update` (`update.nap`, a program: put it in `nabu/`, not in `plugins/`) compares the `.nap` files of a
store with those in `nabu/plugins/`. The store is a PC's folder over WiFi if `update/server.py` runs there (`python server.py
[folder]`, `C:\nabu\store\plugins` if none is given; HTTP and a UDP broadcast, port 5818; `napp_net.inl`), else the
website over HTTPS (`WEB_HOST` and `WEB_PATH` in `update.c`; `update/site.py` makes its folder, `docs/`), else the
`plugins` folder of the network adapter's file store (RetroNET, the HCCA). Each plugin shows the
card's version, the store's version (the manifest's `version=`), and one of these:

- **new**: it is not on the card.
- **update**: another build with a higher version.
- **changed**: another build (the header's CRC differs) with the same version.
- **older**: the store's version is lower.
- **current**: the same build.
- **firmware**: it needs newer firmware (its ABI is higher than the firmware's).
- **not a nap**: the file is not a plugin.

Everything is on the screen, for a joystick with one button: the actions (get all new and updated, get the marked, check
again, the next store, the PC's address, back to the menu), then the plugins, which RETURN or the button marks. Keys for the
same: A, G, R, S, P, ESC; SPACE marks. Left or ESC stops a file that comes over WiFi. Each file is read whole into
memory and checked (its header, its CRC-32) before it replaces the card's copy. A damaged one is left out and
named. The menu uses the new plugins the next time it opens.

"Show the screensavers" (V) is the same for `nabu/screensavers/`: the store's `screensavers` folder (next to `plugins`;
`server.py`'s second folder). They are `.nap`, `.nabu`, `.pak`, `.mx1`, `.mx2` or `.rom` files, and a name may have spaces. All but
a `.nap` have no version: new, changed or current, by every byte. `savers/build.sh` makes the website's; put in its folder only
what its author lets you give out.

## The Intellivision: intv.nap

`napp/intv` is an Intellivision emulator that exists only as a plugin (the firmware has no copy). Put `intv.nap`
in `nabu/plugins/`, and the Intellivision's own EXEC and GROM ROMs in `nabu/plugins/intv/` as `exec.bin` (8192
bytes, MAME's `exec.bin`) and `grom.bin` (2048 bytes, MAME's `ro-3-9503-003.u21`); they are not included.

It opens `.int` and `.itv` anywhere, and `.bin`, `.rom`, `.int`, `.itv` in a folder named `intellivision`, `intv`
or `inty`. An Intellicart `.rom` says where its parts go. A `.bin`/`.int`/`.itv` (16-bit words, big-endian) is
placed by a jzIntv `.cfg` of the same name next to it (`[mapping]` and `[memattr]` RAM lines), else by the usual
cartridge mappings (0, 1, 2, 3, 5, 6, 7, 8, 9): the smallest that holds it whose header's pointers fall in it.
A `.bin` of another size than a NABU ROM's is listed in a plugin's folder from firmware 0.255 on.
A `.zip` in that folder is opened by the plugin itself (any firmware): the cartridge in it, or, when it holds
more than one, a list to choose from (a `[!]` one first; RETURN plays it, ESC goes back to the menu). A `.cfg`
for a `.bin` in a zip goes next to the zip, with the `.bin`'s name.

The CPU (CP1610), the STIC (colour stack and foreground/background modes, coloured squares, the eight MOBs with
their sizes, flips, priority and collisions, delays and border extension, GRAM) and the PSG (AY-3-8914 on the
NABU's AY-3-8910, at the same clock) are emulated; not the ECS or the Keyboard Component.

The Intellivoice is there when its 2K ROM is too: `ivoice.bin` (or `sp0256-012.bin`, MAME's name) in
`nabu/plugins/intv/`, the user's, not included. Its SP0256 and FIFO (`intv/sp0256.inl`) are MAME's (BSD-3-Clause,
Joseph Zbiciak and Tim Lindner). While it talks its samples (9286 a second) are the NABU's channel C as a volume,
as the TI-99's speech is, so the game's own channel C is silent until it stops; four bits of volume make it
rough but clear. Opening the Intellivoice's ROM itself as a cartridge says where to copy it.
On an F18A or PICO9918 the picture is the STIC's 160x192 at 240 of 256 pixels wide; on a TMS9918A it is drawn
in Graphics II with the nearest colours.

Controls: joystick 1 (or the arrows) is the left controller's disc and joystick 2 the right's; a joystick's button
is the side button chosen in the menu (top, lower left or lower right; saved). Space: top buttons; `<<<` or YES:
lower left; `>>>` or NO: lower right; 0-9: the keypad; RETURN: Enter; TAB or ESC: Clear; SYM swaps the
joysticks; TV/NABU: the plugin's menu (help, settings, Quit).

## The PC: pc.nap

`napp/pc` is the firmware's PC/XT (`NabuXt.c`) as a plugin, with two settings more in its menu (TV/NABU), kept in
`plugins/pc.cfg`:

- CPU: 186 (as the firmware's) or 386. The 386 is in real mode (`NabuXt386.inl`): 32-bit registers, operands and
  addresses, FS and GS, and the 386's new instructions; a program finds a 386 (not a 286 or a 486). No protected
  mode and no 387, so DOS extenders and programs that need them do not run.
- Video: CGA (as the firmware's) or VGA. The VGA has mode 13h (320x200 in 256 colours, shown 256 wide as the CGA's
  320 are) and its DAC (ports 3C7h-3C9h, INT 10h AH=10h), and says it is a VGA (INT 10h AX=1A00h); its text modes
  are the CGA's. Mode X too (Wolfenstein 3-D): 256K in four planes, chain 4 off, the sequencer's map mask, the
  graphics controller's write modes 0-3 (the latches, set/reset, rotate, the ALU, the bit mask) and read modes 0-1,
  and the CRTC's start address and offset (pages, scrolling). Not the 16-colour planar modes (0Dh, 0Eh, 10h, 12h):
  their memory works, but they are not shown.
- Clock: 4.77 to 33 MHz, each CPU its own (`clock`, `clock386`): the 186 at first an XT's 4.77 MHz, the 386 16 MHz
  (about a 386SX-16; a 386 does twice the instructions of a 186 at a clock). A program times it by the PC's own
  timer, so it finds the clock set even when the Pico cannot keep up; then the PC just runs slower than real time.
- Sound: the speaker alone, or (at first) an AdLib and a Sound Blaster 2.0 too (`sb`; `NabuXtSb.inl`), on the AY.
  The AdLib (388h): its timers (programs find it by them), and its loudest FM channels played as the AY's tones
  (B and C, A while the speaker is quiet), their envelopes roughly; not the rhythm mode's drums. The Sound Blaster
  (BLASTER=A220 I7 D1 T3): the DSP's 8-bit DMA (single-cycle, auto-init), direct DAC, speaker, IRQ, version 2.01,
  and the 8237's channels; its samples as channel C's volume, a NABU line at a time (to about 15 kHz).

They change at once; a program sees them the next time it looks (Ctrl+Alt+Del starts the PC again).

## A menu of your own: menu.nap

A program named `menu.nap` in the menu's folder (`nabu/`) is started by the firmware (0.247 on) in place of its own
menu: at power on, and again after each program, game or screensaver. It boots what it chooses with
`napp_boot(path)`: the program ends and the firmware checks and boots `path` as its own menu would (a file from the
card's root, saved as the last choice), or one of `*hcca` (the network adapter), `*rom` (the ROM on the NABU's motherboard; `*rom0` for firmware before 0.309),
`*floppy`, `*harddisk`, `*romwbw` (the physical ones), `*saver` (the screensaver as `menu.cfg` has it), `*last` (the
last choice), `*builtin` (the firmware's menu, once). If that cannot be booted, `menu.nap` is started again and
`napp_boot_err()` says why ("Needs an F18A or PICO9918", ...). `napp_opens(path)` says what would open a file:
`NULL` for nothing (the firmware's menu does not list it), `"nabu"`, `"ipl"`, `"msx"`, `"disk"`, `"basic"`, `"nap"`,
a kind (`"nes"`, `"galaga"`, ...: the firmware's driver), or the plugin's `.nap` path. `napp_menu_flags()` has
`NAPP_MENU_NAP` (started as the menu) and `NAPP_MENU_SAVER_NEXT` (the screensaver before ended by its time, with
"All": boot `*saver` now).

If `menu.nap` ends by itself (it returns, TV/NABU) or cannot be started, the firmware's menu is used until power
off, so a broken one never locks you out; deleting or renaming it on a PC brings the firmware's back for good.
`napp/menu` is a first, small one: the folder's entries that something opens, Enter, N, B, Esc.

## Help and settings: TV/NABU

Every emulator should have a help and settings screen, and TV/NABU asks for it. `napp_help_asked()` is true
once for each press (false on firmware before 0.249). `napp_help()` shows it:

- the program's title;
- its settings (each a `t_NappSetting`: a name, its value now, a change by -1 or +1);
- Back to the game, Quit to the menu;
- the controls, one line each (38 characters at most: 40 columns on a TMS9918A).

The sound is silenced while it shows. Up/Down choose, Left/Right/Enter change; Esc or TV/NABU again goes back.
The arrows or joystick 1 choose and change, Enter or its button takes, Esc or the second button of a Master System pad
goes back. A program with a menu of its own has the same with `key_menu(true)` before it and `key_menu(false)` after.

It returns `NAPP_HELP_BACK` or `NAPP_HELP_QUIT`. After Back the program puts its own screen back: the help has
the VDP's memory and registers (an F18A's or PICO9918's own are as at power on). The Atari 2600 (`a26/`) is the
example: its console's switches and the joysticks as settings, then `a26Redraw()`. The Apple IIe opens its own
disk menu for it. A cartridge plugin built on `napp_cart.inl` (nes, gb, pce, snes) gets it by defining
`NAPC_HELP`, `NAPC_SET`, `NAPC_NSET` and `NAPC_REDRAW` (after the VRAM is cleared: a driver on NabuPic.inl calls
`picRedraw()`, the NES its `nesRedraw()`); `napp_fw.h`'s `nfwSwapName`/`nfwSwapDo` are the Joysticks setting. A driver's plugin on `napp_drv.inl` (all the
others) does the same with `NAPD_HELP`, `NAPD_SET`, `NAPD_NSET`, `NAPD_REDRAW`, and `NAPD_PAUSE(c, on)` around the menu if
it plays to a clock (video). Every plugin has one now.

Settings to keep go in a file named as the .nap with `.cfg` (`plugins/a26.cfg`), lines of `name=number`:
`napp_cfg_get(name, default)` reads one, `napp_cfg_set(name, value)` changes it and writes the file. The
Atari 2600's "Monitor (saved)" and the Apple IIe's G (in its menu) use it for a green screen (`green=1`): the
colours' brightness in a phosphor's green; on a TMS9918A black and its three greens by brightness.

`napp_shot(get)` adds "Save a screenshot" (S) to that screen: `get` says how big the program's picture is and gives
a function for each line's colours (0RGB), and 16K of memory the menu may write over. The picture goes to `shots/` in
the menu's folder as `<file> <n>.bmp`. A program with a menu of its own calls `napp_shot_save()`. A firmware driver's
plugin (`napp_cart.inl`, `napp_drv.inl`) has it from `napp_shot.inl`.

TV/NABU ends a program only until it calls `napp_help_asked()` (firmware 0.25 on): from then on it is the
program's menu key, and the program leaves by itself (Quit in its menu: return from `napp_main`, or `napp->leave`).
So one that never asks still ends with TV/NABU, and one that asks must offer a way out. Before the first call (a
disk list at the start, say) TV/NABU still ends it. On 0.249 the menu key was SYM then TV/NABU.

## WiFi

`napp_sym("ESP_netSocket")` and the other `ESP_net*` calls (`src/include/ESP.h`) are the ESP32's sockets: four, TCP and UDP,
plain data (no TLS, no name lookup: ask the router's port 53). `nettest/` uses them all, with `nettest/server.py` on a PC.
`ESP_netCfg` is false, or the address 0, when the picoZ80 is not joined to a network. `ESP_netRecv` returns at once: 0 bytes is
nothing yet or the end (`ESP_netSocket(n, 0x20, ...)` then gives 0). Give it 8192 bytes: the ESP32 takes that much from
the socket whatever was asked for, and what does not fit is lost. `ESP_netSend`'s count is never set. In MAME
they use the PC's network.

`napp_net.inl` has what most programs want of them: `nnReady`, `nnLookup` (a name's address), `nnTime`, `nnFind` (a server
on the own network) and `nnGet` (a file by HTTP). With `#define NN_TLS` before it, `nnGet` does HTTPS too: `napp_tls.inl`,
BearSSL (`bearssl/`), TLS 1.2, the server's certificate checked against `bearssl/napp_roots.h`. The program's folder then
needs `sources.txt` with `bearssl/*.c` and `nettest/`'s `cflags.txt`; it costs about 60K of code and 30K of memory.

`napp_roots.h` has only the roots GitHub's certificates need. A program for any site, such as the web browser, names a longer
list with `#define NN_ROOTS "web/webroots.h"`: Mozilla's, made by `web/mkroots.py`. `NN_ESC` names the program's own test for
ESC, for one that reads the keys itself.

The web browser (`web/`, its WiFi part in `NabuWebNet.inl`) asks over WiFi first, follows redirects, and keeps a server's
connection for the next file. If WiFi cannot get something (no network, or a server with only TLS 1.3), it asks the network
adapter, but never for a page whose certificate is wrong. TV/NABU, "Internet" chooses WiFi only or the adapter only. Started
without a file it opens its own page. Up at the top of a page goes to the address bar.

## Writing one

```c
#include "napp.h"

NAPP_MAIN                       // int napp_main(const t_NappApi *api)
{
    napp_init(api);
    con_init(0);                // text screen, 40 or 80 columns as the menu has it
    con_printf("Hello\n");
    con_show();
    while (key_get() != 'q')    // key_get() calls api->idle()
        ;
    return 0;                   // back to the menu
}
```

- **The API** (`t_NappApi` in `NabuApp.h`):
  - `idle()`, `millis()`, `micros()`, `log()`;
  - `in(port)` and `out(port, value)` for the NABU's ports (VDP accesses are spaced as a TMS9918A needs; an F18A or
    PICO9918 gets them at the bus's pace);
  - `key()`;
  - `joy(n)`: joystick 1 or 2 as it is now (`NAPP_JOY_x`). It is newer than the rest: `joy_get()` checks `size` first;
  - the SD card: `sdList`, `sdSize`, `sdRead`, `sdWrite` (create or replace), `sdWriteAt`;
  - a block of free memory, `mem`/`memLen`;
  - the menu's font, and what the screen can do;
  - `time()`: the ESP32's clock;
  - interrupts and the rest of the firmware (firmware 0.236 on; the library's `napp_*` wrappers check `size`):
    - `timerStart(hz, fn, ctx)` / `timerStop`: up to 3 periodic interrupts (1 Hz to 200 kHz), e.g. for samples on
      the PSG. `fn` runs in the interrupt: short, and from SRAM if the program is there;
    - `lock()` / `unlock()`: interrupts off around what `fn` shares with the program;
    - `irq(n, handler)`: any RP2350 interrupt that is free, on Core 1 (not in the host build);
    - `sym("name")`: the firmware's own functions and data (`natExports` in `NabuNative.c`: ESP32 files, network,
      clock, VDP, physical bus), NULL if missing; `"cpu"` is the `t_Z80CPU **` they take;
    - `core0(fn, ctx)`: `fn` on Core 0, waited for. The `ESP_*` functions are Core 0's.

    - `hccaOpen()` and `hccaRead`/`hccaWrite`/`hccaAvail`/`hccaRoom`/`hccaLost` (library: `hcca_*`): the HCCA, its
      bytes moved by the firmware in an interrupt (the NABU's /INT) into 8K in / 2K out buffers. While it is open,
      PSG register 14 and the port directions in register 7 are the firmware's. The library's `rn_*` uses it when
      it is there;
    - `in()`/`out()` are each whole even with interrupts: a timer may write the PSG while the program does (each
      side's PSG register select is kept). Leave the VDP to one side, though: its accesses come in pairs;
    - `sym()` also has the SDK's GPIO, DMA and PIO claim functions and the Z80 core (`z80_run`, `z80_int`, ...);
    - `irq()` takes Timer 1's alarm interrupts 1-3 too (firmware 0.239 on), when `timerStart` is not using that
      alarm: the program then drives the alarm's registers itself (as the SCI, Another World and video drivers do);
    - `leave()` (firmware 0.239 on): back to the menu from wherever the program is, as if `napp_main` returned.

    The firmware stops the timers, closes the HCCA and puts the interrupts back when the program ends, however it ends. Anything
    else the program does to the RP2350 (its registers are all reachable) it has to undo itself.
- **Call `api->idle()`** (or `key_get()`) in every loop that waits. It reads the keyboard, and the TV/NABU key ends
  the program from inside it.
- **The library** (`napp_lib.c`, linked in by `build.sh`):
  - the parts of a C library you usually need (`mem*`, `str*`, `strto*`, `ato*`, `qsort`, `bsearch`, ctype,
    `snprintf`/`sprintf` with `%s %c %d %i %u %x %p`, flags, widths and precisions (`%.*s`), `sscanf` without floating point);
  - a bump heap over `api->mem`;
  - a text console;
  - key codes, and `key_joy(true)` to have joystick 1 as the arrows and RETURN in `key_get()`;
  - a sorted folder listing (`napp_dir`);
  - a RetroNET client for the network adapter's file store (`rn_*`).

  There is no other C library: `build.sh` links with `-nostdlib`. Floating point is soft by default; a `cflags.txt`
  beside the source can ask for the FPU (`-march=armv8-m.main+fp+dsp -mfloat-abi=softfp`, as the drivers' plugins do).
- **Memory.**
  - The program is loaded into SRAM if it fits (about 300 KB of code, data and bss, plus a 16 KB stack); otherwise
    into PSRAM.
  - A bigger program is split (firmware 0.239 on): `build.sh` keeps `.time_critical*`, data and bss in SRAM and
    puts the rest of the code and constants, and anything in a `.psram*` section, in a "far" part that is loaded into
    PSRAM, as the firmware's own code is in flash. Mark what must be fast with
    `__attribute__((section(".time_critical.name")))`. `build.sh` picks this by itself when the program does not
    fit (`napp_far.ld`); such a file is ABI 3 and needs firmware 0.239 or later, others stay ABI 2.
  - `api->mem` is a few megabytes of PSRAM. It is cached, but slower than SRAM for random access.
  - Keep large buffers in `api->mem`, not in bss: bss is part of what has to fit in SRAM.
- **Relocation.**
  - `build.sh` links the program twice, at 0 and at 1 MB. `mknap.py` records the words that differ: those are the
    relocations.
  - The code is built with `-mword-relocations`, so every address is a 32-bit word the loader can fix.
  - If anything else differs, the build stops.
- **Speed.** A port access is a real NABU bus cycle, about a microsecond. Everything else runs at the RP2350's speed.

## The file format

    t_NappHeader (64 bytes: "NRP2", ABI, sizes, entry, relocation count, flags, CRC-32, name)
    the image, linked at address 0
    the relocations: 32-bit offsets of words in the image that get the load address added
    with NAPP_F_FAR: the far part's size and bss size (32 bits each), then the far part, linked at 0x10000000

In a far file a relocation's bit 1 says the word is in the far part, and bit 0 that it points into the far part
(it gets the far part's address minus 0x10000000 added instead).

A program built for a newer ABI than the firmware has is refused with a message, not run.

## The firmware's drivers as plugins

`napp_fw.h` stands in for the firmware: it defines what the drivers include (the Z80CPU structure, the console's
keys, the PSG, the VDP, the ESP32's files, the Core 0 queue, Timer 1) on top of the API, so a driver builds
unchanged under `#ifdef NAPP_PLUGIN`. Two mains go with it:

- `napp_cart.inl`: a driver given a file (a cartridge) in memory: `NAPC_TITLE`, `NAPC_START`, `NAPC_LINE`/`RUN`.
- `napp_drv.inl`: a driver that reads its files itself: `NAPD_TITLE`, `NAPD_START(cpu, file)` (NULL, or why not),
  `NAPD_LINE`/`NAPD_RUN`, and `NAPD_KEEP` (memory left for `napp_alloc`), `NAPD_F18A` (refused on a TMS9918A),
  `NAPD_BEFORE` (the key mode: `NFW_KEYS_RAW`, `NFW_KEYS_NOJOY`, `NFW_KEYS_ARROWS` with `nfwJoyButton`).

The driver's PSRAM banks (`MEMORY_PAGE_BANKS`) are what `api->mem` has room for, up to 93.

## Testing in MAME

(The MAME side, `mame/`, is not published yet.)

The PC build of the firmware (`picoz80fw.dll`) cannot run Arm code. It runs its own built-in copy of the program
named in the header instead (`mame/picoz80native.c`), which is how `mame/test.py native` tests the file manager.
The drivers' plugins are built into it the same way (`mame/picoz80nap_<name>.c`, their names renamed in the
object, their variables as new at each start); `test.py p-<test>` runs a firmware test with the plugin in
`plugins/`.

## Z80 programs and the SD card

A Z80 program (a `.nabu` booted from the menu) can also use the SD card, through ports 30h and 31h. See `NSD.md`.
