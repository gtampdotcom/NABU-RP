# NABU-RP

NABU PC firmware and plugins, for the picoZ80 board. The plugins, with pictures and downloads:
<https://gtampdotcom.github.io/NABU-RP/>

NABU-RP has a triple meaning: RP2350, roleplay (it pretends to be other systems) and the best one, it makes the word
(na)BURP!

**A modified derivative of the [picoZ80 project](https://eaw.app) by Philip Smart, engineers@work (eaw.app).** The board,
its firmware framework, the ESP32 firmware and the web interface are Philip Smart's work. This is not the original project,
and its author has not endorsed it and is not responsible for it. The original sources: <https://git.eaw.app/eaw/pico>.

The picoZ80 is a board with an RP2350 and an ESP32 that takes the place of a Z80. This version makes it at home in a NABU PC:
a boot menu, disks and programs from an SD card, and plugins that run other machines' software on the NABU's own screen,
keyboard, joysticks and sound.

## What was changed

Changed and added in 2026 by GTAMP and the NABU persona contributors:

- **New:** the NABU drivers (`src/drivers/NABU/` and their headers in `src/include/drivers/NABU/`), the firmware image
  `src/model/NabuZ80/`, and the plugins and programs (`napp/`), all in `pico/projects/tzpuPico/`.
- **Changed for it:** the Z80, ESP32, flash, USB and debug shell sources in `src/`, the memory maps of `src/model/`, the
  configuration generators and pages in `esp32/`, and the setup and build scripts.
- **Left out:** the original's hardware designs, data sheets, simulator, tools and sample disks. Get those from the original
  project.

## Where things are

| Folder | What it is |
|---|---|
| [`pico/projects/tzpuPico/napp/`](pico/projects/tzpuPico/napp) | **The plugins' source**, a folder for each: see the table below |
| [`pico/projects/tzpuPico/src/drivers/NABU/`](pico/projects/tzpuPico/src/drivers/NABU) | **The NABU firmware's source**: the boot menu, the NABU itself, ColecoVision, SG-1000, Master System, Game Gear, MSX and MSX2 |
| `pico/projects/tzpuPico/src/` | The rest of the firmware: the Z80, SD card, USB and ESP32 links (Philip Smart's, with changes) |
| `pico/projects/tzpuPico/esp32/` | The ESP32's firmware and web pages (Philip Smart's, with small changes) |
| `pico/projects/Z80/`, `Zeta/` | The Z80 library |
| `docs/` | The website, with the plugins ready to use |

In a plugin's folder:

- `<name>.c` starts it, and includes the rest;
- `Nabu<...>.c` and `.inl` are the machine or program itself;
- `manifest.txt` has its version and the files it opens, `about.txt` and `screen.png` what its page on the website shows.

What several plugins share is in `napp/` itself (`napp.h` and `napp_*`) and in `src/drivers/NABU/` (`NabuPic.inl`, the picture;
`NabuZip.inl`; `m6502.inl`). The folders are where the original project has them, so that its updates can be merged.

## What it does

- **Boot menu** from the SD card, for the keyboard or a one-button joystick. Programs can also come from the network adapter
  (HCCA) without a card. Favourites, and what else is on the main menu, are chosen in its settings (firmware 0.332).
- **NABU:** the network adapter, `.nabu` programs, RetroNET files, floppy and hard disk images, a virtual RomWBW card.
- **Built in:** ColecoVision, SG-1000, Master System, Game Gear, MSX, MSX2 and a text viewer.
- **Plugins** (`.nap` files in the card's `nabu/plugins/`), each with its source in `napp/<name>/`:

| Plugin | Runs | Its main source |
|---|---|---|
| [`a26`](pico/projects/tzpuPico/napp/a26) | Atari 2600 | `NabuA26.c` |
| [`adam`](pico/projects/tzpuPico/napp/adam) | Coleco Adam | `adam.c`, `NabuAdamNet.inl` (the Z80 is in `fujinet/`) |
| [`agi`](pico/projects/tzpuPico/napp/agi) | Sierra AGI games | `NabuAgi.c`, `NabuAgi.inl` |
| [`apple2e`](pico/projects/tzpuPico/napp/apple2e) | Apple IIe | `apple2e.c` |
| [`arcadia`](pico/projects/tzpuPico/napp/arcadia) | Emerson Arcadia 2001 | `NabuArcadia.c`, `Nabu2650.inl` |
| [`asteroid`](pico/projects/tzpuPico/napp/asteroid) | Asteroids | `NabuAst.c`, `astboard.c` |
| [`astrocade`](pico/projects/tzpuPico/napp/astrocade) | Bally Astrocade | `NabuAstro.c` (the Z80 is in `zx/`) |
| [`atari5200`](pico/projects/tzpuPico/napp/atari5200) | Atari 5200 | `atari5200.c`, `NabuA52.inl`; the rest is `atari8/` |
| [`atari7800`](pico/projects/tzpuPico/napp/atari7800) | Atari 7800 | `NabuA78.c` |
| [`atari8`](pico/projects/tzpuPico/napp/atari8) | Atari 800XL | `NabuA8.c`; its FujiNet: `napp_fuji.inl`, `napp_tnfs.inl` |
| [`awe`](pico/projects/tzpuPico/napp/awe) | Another World | `NabuAwe.c` |
| [`c1p`](pico/projects/tzpuPico/napp/c1p) | Ohio Scientific Challenger 1P | `NabuOsi.c` |
| [`c64`](pico/projects/tzpuPico/napp/c64) | Commodore 64 | `NabuC64.c` |
| [`channelf`](pico/projects/tzpuPico/napp/channelf) | Fairchild Channel F | `NabuChf.c`, `NabuF8.inl` |
| [`coco3`](pico/projects/tzpuPico/napp/coco3) | Tandy Color Computer 3 | `NabuCoco3.c`, `NabuCoco*.inl`, `Nabu6309.inl` |
| [`cpc`](pico/projects/tzpuPico/napp/cpc) | Amstrad CPC 6128, CPC Plus and GX4000 | `NabuCpc.c`, `NabuCpc*.inl` |
| [`creativision`](pico/projects/tzpuPico/napp/creativision) | VTech CreatiVision | `NabuCrv.c` |
| [`doom`](pico/projects/tzpuPico/napp/doom) | Doom | `NabuDoom.c`, `doom/` |
| [`flashback`](pico/projects/tzpuPico/napp/flashback) | Flashback | `NabuFlash.c`; the engine is in `rs/` |
| [`fujinet`](pico/projects/tzpuPico/napp/fujinet) | FujiNet's online games for the MSX, ColecoVision and Master System | `fujinet.c`, `Fc*.inl` |
| [`galaga`](pico/projects/tzpuPico/napp/galaga) | Galaga | `NabuGal.c`, `galaga/` |
| [`gauntlet`](pico/projects/tzpuPico/napp/gauntlet) | Gauntlet | `NabuGaunt.c`, `m68k.inl`, `tms5220.inl` |
| [`gb`](pico/projects/tzpuPico/napp/gb) | Game Boy and Game Boy Color | `NabuGb.c` |
| [`gng`](pico/projects/tzpuPico/napp/gng) | Ghosts'n Goblins | `NabuGng.c`, `gngboard.c` (the 6809 is in `vectrex/`, the Z80 in `galaga/`) |
| [`h89`](pico/projects/tzpuPico/napp/h89) | Heathkit H89 | `NabuH89.c` (the Z80 is in `fujinet/`) |
| [`intv`](pico/projects/tzpuPico/napp/intv) | Intellivision | `intv.c`, `sp0256.inl` |
| [`lynx`](pico/projects/tzpuPico/napp/lynx) | Atari Lynx | `lynx.c`, `handy/` |
| [`mspacman`](pico/projects/tzpuPico/napp/mspacman) | Ms. Pac-Man and Pac-Man | `NabuPac.c`, `pacboard.c` (the Z80 is in `galaga/`) |
| [`nes`](pico/projects/tzpuPico/napp/nes) | NES | `NabuNes.c`, `NabuNesMap.inl` |
| [`odyssey2`](pico/projects/tzpuPico/napp/odyssey2) | Magnavox Odyssey 2 | `NabuOdyssey2.c`, `NabuI8048.inl`, `NabuVoice.inl` |
| [`pc`](pico/projects/tzpuPico/napp/pc) | PC: XT or 386, CGA, VGA, Tandy, Hercules, Plantronics, AdLib, Sound Blaster, EMS, XMS, a mouse | `NabuXt.c`, `NabuXt*.inl` |
| [`pce`](pico/projects/tzpuPico/napp/pce) | PC Engine | `NabuPce.c` |
| [`pmd85`](pico/projects/tzpuPico/napp/pmd85) | Tesla PMD 85-1 | `NabuPmd.c`, `NabuI8080.inl` |
| [`sci`](pico/projects/tzpuPico/napp/sci) | Sierra SCI games | `NabuSci.c`, `NabuSci*.inl` |
| [`snes`](pico/projects/tzpuPico/napp/snes) | SNES | `NabuSnes.c` |
| [`studio2`](pico/projects/tzpuPico/napp/studio2) | RCA Studio II | `NabuStudio2.c`, `NabuCdp1802.inl`, `cart/` |
| [`text`](pico/projects/tzpuPico/napp/text) | Text files | `src/drivers/NABU/NabuText.c` (the firmware has it too) |
| [`ti99`](pico/projects/tzpuPico/napp/ti99) | TI-99/4A | `NabuTi.c`, `NabuTiDisk.inl` |
| [`trs80m2`](pico/projects/tzpuPico/napp/trs80m2) | TRS-80 Model II | `NabuM2.c`, `NabuM2Cpm.inl` (the Z80 is in `fujinet/`) |
| [`vectrex`](pico/projects/tzpuPico/napp/vectrex) | Vectrex | `NabuVec.c`, `NabuVx.inl`, `Nabu6809.inl` |
| [`vic20`](pico/projects/tzpuPico/napp/vic20) | Commodore VIC-20 | `NabuVic20.c` |
| [`video`](pico/projects/tzpuPico/napp/video) | Video files | `NabuVideo.c` |
| [`web`](pico/projects/tzpuPico/napp/web) | Web pages | `NabuWeb.c` |
| [`zx`](pico/projects/tzpuPico/napp/zx) | ZX Spectrum 128K +2, 48K and Pentagon | `NabuZx.c`, `NabuZx*.inl` |

**Online games:** `a26`, `adam`, `apple2e`, `arcadia`, `astrocade`, `atari5200`, `atari7800`, `atari8`, `c1p`, `c64`, `channelf`, `coco3`, `fujinet`,
`h89`, `intv`, `lynx`, `nes`, `odyssey2`, `pc`, `pmd85`, `studio2`, `trs80m2` and `zx` have a
[FujiNet](https://fujinet.online) of their own, over the picoZ80's WiFi: FujiNet's lobby and its games, and programs from TNFS servers. No FujiNet
and no PC are needed. The games are not included: they come from FujiNet's servers when you choose them. The sources: `napp_lobby.inl`
(the list), `napp_tnfs.inl`, `napp_fuji.inl` (the device) and `napp_fuji*.inl` (how each machine reaches it).

All of them run on the NABU's own TMS9918A. Most look better with an F18A or a PICO9918, which have more colours and a finer picture.

**No games and no system ROMs are included**, except C-BIOS for the MSX, which is free. Use your own: each machine's go in a folder of its own in
`nabu/plugins/`, such as `nabu/plugins/coleco/coleco.rom`. The website's ROM page (`docs/roms.html`) has the names and hashes. NABU's ROMs are not
needed either: the firmware starts the network adapter, floppy and hard disks with its own code. The ROM on your NABU's
motherboard is in the menu too, and another one can be started from the SD card.

Games go anywhere in the card's `nabu` folder. Most are known by their ending, but a `.bin` or `.rom` needs a folder whose
name says what it is for, such as `nabu/atari2600` or `nabu/nes`. The website's games page (`docs/games.html`) lists every
name that works, and the zip for the SD card has a folder for each machine with a `readme.txt` of them.

## Getting the plugins

With the picoZ80 on your WiFi, put `update.nap` in the card's `nabu` folder and start it from the menu. It gets the plugins
from a PC on your network (`napp/update/server.py`), from the website, or from the network adapter. "Show the screensavers" in it
does the same for the screensavers (the card's `nabu/screensavers`; `napp/savers` builds the website's). `docs/` is that website:
`napp/update/site.py` makes it from the plugins that were built.

By hand: `docs/NABU-RP-sdcard.zip` has update.nap, all the plugins and the screensavers in their folders, and a folder for each
machine's system ROMs (a `readme.txt` in it says which). Extract it onto the SD card. Without a card reader, upload
`docs/NABU-RP-sdcard.tar`, which has the same files, with the board's File Manager: it unpacks it by itself (`docs/sdcard.html` shows how).

**Anyone can write a `.nap`** and run it from the SD card: see
[the guide](pico/projects/tzpuPico/napp/README.md). Nothing needs to be signed or approved.

## Building

**The firmware**, on Linux or WSL, with CMake, Python 3, the Arm GNU toolchain, the Pico SDK and pico-extras.
`pico/setup_picoZ80.sh` is the original's way to get them; it fetches the original's sources too. By hand:

    cd pico/projects/tzpuPico
    cp $PICO_SDK_PATH/external/pico_sdk_import.cmake $PICO_EXTRAS_PATH/external/pico_extras_import.cmake .
    mkdir -p build && cd build
    cmake -DCMAKE_BUILD_TYPE=Release -DPICO_PLATFORM=rp2350-arm-s -DPICO_BOARD=picoZ80 ..
    make NabuZ80_0x10020000

with `PICO_SDK_PATH`, `PICO_EXTRAS_PATH` and `PICO_PATH` (the `pico` folder) set.

After a change to the boot menu (`src/drivers/NABU/menu/nabumenu.asm`) or the boot ROM (`nabuboot.asm`), run `mkmenu.py`
there; it needs [sjasmplus](https://github.com/z00m128/sjasmplus).

**A plugin**, from `pico/projects/tzpuPico/napp`:

    ARMBIN=/path/to/arm/bin bash build.sh gb "Game Boy" gb/gb.c

The result is `build/gb/gb.nap`. Plugins can be built without the Pico SDK and without building the firmware.

## Installing the firmware

**First, the author's own update.** New picoZ80 boards come with ESP32 firmware that works over USB only, and Windows 11 no
longer connects to the older versions of it. Follow the
[ESP32 update package](https://eaw.app/picoz80-usermanual/#esp32-update-package) section of the picoZ80 User Manual (you need
4.24 or later) until the board's web page opens on your PC at `http://192.168.7.1`. USB is enough for everything below. WiFi is
optional: it needs the "WiFi + USB" firmware from the same package. Read
the author's [notes on networking](https://eaw.app/picoz80/#networking) first, as the board is not radio certified.

Then keep a copy of your SD card and your `config.json`.

1. On the board's web page, under *Firmware > RP2350*, send `NabuZ80_0x10020000.bin` to partition 1 with all the tick boxes
   empty. For a later version this is the only step.
2. The first time, open *Config > Editor* and paste
   `pico/projects/tzpuPico/esp32/config/config_NABU-Menu_NABU-PC.json` over what is there. If you have changed the network
   settings, keep your own `"esp32"` part, the last one in the file. Press *Save*; the old file is kept as `config.json;1`.
3. Choose *Actions > Reload RP2350 Config*: the board does not read the file by itself.

The website has the firmware built, too: `docs/firmware/NabuZ80_0x10020000.bin`.

**The SD card** (FAT32) needs `config.json` and `webfs/` from the board's own card, and `nabu/` for NABU-RP's programs, plugins
and screensavers. `tmp/` is needed for updates; the board makes it if it is missing. The rest of what came on the card is not
needed for the NABU: `config/` (for the Persona page), `recovery/` (a spare copy of the web page's files), the version files, and
`roms/`, `dsk/`, `qd/` and `ram/` (for other computers).

## Licences and credits

Copyright (c) 2019-2026 Philip Smart <https://eaw.app>; changes (c) 2026 GTAMP and the NABU persona contributors.
The software is under the **GNU GPL v3**; the original's documentation is CC BY-NC-SA 4.0. See
[NOTICE](pico/projects/tzpuPico/NOTICE), [LICENSE](pico/projects/tzpuPico/LICENSE) and
[LICENSE-SOFTWARE.txt](pico/projects/tzpuPico/LICENSE-SOFTWARE.txt). picoZ80, engineers@work and eaw.app are Philip Smart's
trademarks, named here only to say what this is made from and for.

With work by others, each under its own licence, named in the sources:
the [Z80 library](https://github.com/redcode/Z80) (Manuel Sainz de Baranda y Goñi),
[doomgeneric](https://github.com/ozkl/doomgeneric) and Chocolate Doom (id Software, Simon Howard and others),
[MAME](https://github.com/mamedev/mame) (Asteroids', Galaga's, Gauntlet's, Ghosts'n Goblins' and Ms. Pac-Man's boards, the CoCo 3's characters, the Astrocade, the Atari 7800, the CreatiVision, the Arcadia 2001's characters (GPL v2 or later), and how many chips and machines behave), Musashi (Karl Stenerud),
[ScummVM](https://www.scummvm.org) (what is known of AGI, SCI and Another World), the Parrot Cart plugins,
[REminiscence](https://github.com/cyxx/REminiscence) (Gregory Montoir; the engine of Flashback, which has no licence stated by its author),
[Handy](https://github.com/libretro/libretro-handy) (K. Wilkins, zlib; the Atari Lynx, by way of [parrot-plugin-lynx](https://github.com/plasticbugs/parrot-plugin-lynx)),
[C-BIOS](http://cbios.sourceforge.net/), [BearSSL](https://bearssl.org) (Thomas Pornin),
[FujiNet](https://github.com/FujiNetWIFI/fujinet-firmware) (GPL v3: the Atari 2600's text and pictures, with Omegamatrix's 36 character kernel; the Studio II's cartridge; and how its devices behave),
[DigiRain](https://github.com/eej/nabudigirain) (Erik E. Johnson, with emutyworks' fonts and a random routine by way of ARTRAG, John Hassink and
Huey of Trilobyte), [pl_mpeg](https://github.com/phoboslab/pl_mpeg) and the Raspberry Pi Pico SDK.
