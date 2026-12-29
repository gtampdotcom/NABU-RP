/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuMenu.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - boot menu
//
//                  Shown at power on and after every NABU reset, in place of the IPL. It offers:
//                    - an SD card browser. A .nabu is fast booted: put in RAM where the IPL loads it and
//                      started the way the IPL does, without the IPL or an adapter. If it is named as a
//                      segment (000001.nabu) the virtual adapter then serves the others in its folder,
//                      any other program finds the real adapter. A .pak is booted by the stock IPL from
//                      the virtual adapter, other segments being served from the same folder. A 4K or
//                      8K .bin or .rom is run as the IPL, with the real adapter. A .rom that is an
//                      MSX cartridge turns the NABU into an MSX1 (NabuMSX.c). If there is a 32K
//                      msxbios.rom in the start directory or the root, that is its BIOS. A .mx2, or a .rom
//                      in a folder named msx2, is for an MSX2 (NabuMsx2.c, on any VDP: on a TMS9918A in
//                      Graphics II; msx2.rom and msx2ext.rom are its BIOS, if they are there). A .mxd, or a
//                      .dsk in a folder named msx2, is a disk with SymbOS or an MSX-DOS program for it (NabuMsx2Disk.c). A .bas is
//                      run by MSX BASIC, of an MSX2 in a folder named msx2, else of an MSX1: msxbios.rom, or msx2.rom
//                      and msx2ext.rom, have to be there. A .col turns it
//                      into a ColecoVision, whose BIOS has to be there as coleco.rom, and a .sg into an
//                      SG-1000 (NabuConsole.c). .sms and .gg turn it into a Master System and a Game Gear,
//                      a .nes into a NES (NabuNes.c), a .pce into a PC Engine (NabuPce.c), a .gb or .gbc into a
//                      Game Boy or a Game Boy Color (NabuGb.c), a .sfc or .smc into a SNES (NabuSnes.c), a .a26 (or a .bin
//                      in a folder named atari2600, 2600 or vcs) into an Atari 2600 (NabuA26.c) and a .zip with
//                      Galaga's ROMs into Galaga (NabuGal.c), if the VDP is an F18A or a PICO9918. So does a
//                      Sierra AGI game (NabuAgi.c): a .zip of its files, or the LOGDIR of a folder of them. A .vec
//                      or .gam turns it into a Vectrex (NabuVec.c), whose ROM has to be there as
//                      vectrex.rom, with any VDP. The folder a .rom or .bin is in can say what it is:
//                      coleco, cv, sg1000, sms, gg, msx, msx2, nes, pce, gb, gbc, snes, vectrex, atari2600 and the like (menuFolders).
//                      A .zip that is not Galaga or an AGI game may hold one game of any of these kinds
//                      but a disk or a .bas: it is unpacked, and is in the zip's folder as far as its kind goes;
//                      a .txt, .asc, .nfo, .diz, .me, .md, .log, .1st or .doc is shown by the text viewer (NabuText.c),
//                      with any VDP. U on a .zip unpacks it into a folder of its name next to it (name-1, ... if there
//                      is one): the zip and each file in it have to fit in 4M together;
//                    - the real network adapter: the virtual one is detached, the boot ROM (menu/nabuboot.asm)
//                      talks to the motherboard UART. It also starts the floppy and hard disks;
//                    - the NABU's own ROM, on its motherboard, with the real adapter. No ROM of NABU's is in
//                      the firmware: another one can be booted as a file (4K or 8K, .bin or .rom);
//                    - Settings: the width of the screen, 40 columns or 80 on an F18A or a PICO9918, the
//                      autoboot's seconds or off, and the screensaver: a file in screensavers/ in the start
//                      directory, booted after 30 seconds or so many minutes without a key, or by "Test
//                      screensaver". NAME.f18a.EXT is not listed: it is booted instead of NAME.EXT on an F18A or a
//                      PICO9918. A program goes back to the menu with A5h out to port 2Dh (NabuMenu_Return; an MSX
//                      one through NabuMSX.c). After the files: Random (one of them each time) and All (each in
//                      turn for 30 seconds, ended from here: NabuMenu_SaverDue, then the menu starts the next at
//                      once; a key ends it as it ends any screensaver);
//                    - the last choice, also booted after a countdown.
//
//                  The menu is a Z80 program (menu/nabumenu.asm) mapped over the IPL ROM, using the
//                  NABU's own screen (text mode, or on a TMS9918A a bitmap, for colours) and keyboard. It talks to this driver through ports 0x30-0x31,
//                  which go back to the bus once a choice is booted. SD card work runs on Core 0.
//
//                  Interface parameter "file": start directory (default "nabu"). menu.cfg in it holds
//                    timeout=<seconds>   autoboot delay, 0 = never
//                    timeout=instant     the last choice at once after power on or a reset, the menu not shown;
//                                        TV/NABU pressed meanwhile, or no menu.cfg, and the menu is there; held
//                                        since before that, it is there when it is let go
//                    boot=hcca | rom | <file>  last choice
//                    at=/<folder>/<entry>                where the browser was then
//                    columns=40 | 80     of the screen, 80 on an F18A or a PICO9918 (Settings)
//                    saver=<file>        the screensaver, in screensavers/, or *random or *all (Settings)
//                    saverwait=<minutes> before it starts, 5 if not there, or 30s (Settings)
//                    moonsound=0         an MSX has no MoonSound (it has by default: its FM heard on the AY)
//                    msxspeed=1-4 | max  the MSX2's Z80: times an MSX's, or as fast as it goes (1 if not there)
//                    msxvdp=1|2|4|8|instant  its VDP's commands (1 if not there); [turbo] in a file's name: max, instant
//                    msxpicture=picoz80  an MSX2's picture by the picoZ80, not by a PICO9918 that is a V9938
//                  What the main screen shows, favourites too, is in mainmenu.cfg (NabuMenuFav.inl).
//                  timeout is in the Settings too: off, instant, 3, 5, 10, 15, 20, 30 or 60.
//                  and is rewritten when the choice, the place or a setting changes. After a reset the browser is
//                  where it was, after power on where it was when something was last booted. If a file was booted
//                  from it, or the screensaver started in it, the menu goes back into it after the reset.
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
#include <stdlib.h>
#include <ctype.h>
#include <strings.h>
#include <pico/printf.h>
#include <pico/stdlib.h>
#include "pico/util/queue.h"
#include "hardware/watchdog.h"
#include "ESP.h"
#include "intercore.h"
#include "drivers/NABU/NabuPC.h"
#include "drivers/NABU/NabuHCCA.h"
#include "drivers/NABU/NabuMenu.h"
#include "drivers/NABU/NabuMSX.h"
#include "drivers/NABU/NabuMsxBas.h"
#include "drivers/NABU/NabuMsx2Disk.h"
#include "drivers/NABU/NabuDisk.h"
#include "drivers/NABU/NabuConsole.h"
#include "drivers/NABU/NabuF18A.h"
#include "drivers/NABU/NabuVec.h"
#include "drivers/NABU/NabuGal.h"
#include "drivers/NABU/NabuGaunt.h"
#include "drivers/NABU/NabuC64.h"
#include "drivers/NABU/NabuAgi.h"
#include "drivers/NABU/NabuSci.h"
#include "drivers/NABU/NabuAwe.h"
#include "drivers/NABU/NabuDoom.h"
#include "drivers/NABU/NabuXt.h"
#include "drivers/NABU/NabuWeb.h"
#include "drivers/NABU/NabuNative.h"
#include "drivers/NABU/NabuNet.h"
#include "drivers/NABU/NabuVideo.h"
#include "drivers/NABU/NabuTi.h"
#include "drivers/NABU/NabuNes.h"
#include "drivers/NABU/NabuGb.h"
#include "drivers/NABU/NabuA26.h"
#include "drivers/NABU/NabuText.h"
#include "drivers/NABU/NabuMenuRom.h"
#include "NabuZip.inl"
#include "drivers/NABU/NabuBootRom.h"               // menu/nabuboot.asm: the network adapter, floppy and hard disk.
#ifndef NABU_HOST
#include "hardware/regs/addressmap.h"
#include "hardware/regs/sysinfo.h"
#include "hardware/clocks.h"
#include "hardware/xip_cache.h"
#include "flash_ram.h"
#endif

// What menu.cfg calls the NABU's own ROM, on its motherboard (boot=), and the screen. reva, ver14p: the ROMs that an
// older firmware had in it.
#define NMENU_ROM_CFG   "rom"
#define NMENU_ROM_TITLE "ROM"

static t_NabuMenu *menu = NULL;
#define MENU_BUF    __attribute__((section(".psram.menu")))    // Core 0's, for a job: not in SRAM, which is full.
static t_Z80CPU   *menuCpu = NULL;

// ---------------------------------------------------------------------------
// Core 0 jobs
// ---------------------------------------------------------------------------
static bool menuIsNabu(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && strcasecmp(dot, ".nabu") == 0;
}

// An IPL ROM image, if its size is right, or .rom only, an MSX cartridge.
static bool menuIsRom(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && (strcasecmp(dot, ".bin") == 0 || strcasecmp(dot, ".rom") == 0);
}

// Folders whose name says what a .rom or a .bin in them is. NCON_NONE: an MSX1 cartridge.
static const struct { const char *name; t_NabuConsole con; } menuFolders[] = {
    { "coleco", NCON_COLECO }, { "colecovision", NCON_COLECO }, { "cv", NCON_COLECO },
    { "sg", NCON_SG1000 }, { "sg1000", NCON_SG1000 }, { "sg-1000", NCON_SG1000 },
    { "sms", NCON_SMS }, { "mastersystem", NCON_SMS }, { "master system", NCON_SMS },
    { "gg", NCON_GG }, { "gamegear", NCON_GG }, { "game gear", NCON_GG },
    { "msx", NCON_NONE }, { "msx1", NCON_NONE }, { "msx2", NCON_MSX2 }, { "msx2+", NCON_MSX2 },
    { "nes", NCON_NES }, { "famicom", NCON_NES },
    { "pce", NCON_PCE }, { "pcengine", NCON_PCE }, { "pc engine", NCON_PCE }, { "tg16", NCON_PCE },
    { "turbografx", NCON_PCE }, { "turbografx-16", NCON_PCE },
    { "vectrex", NCON_VEC }, { "vec", NCON_VEC },
    { "gb", NCON_GB }, { "gameboy", NCON_GB }, { "game boy", NCON_GB }, { "dmg", NCON_GB },
    { "gbc", NCON_GB }, { "gameboy color", NCON_GB }, { "game boy color", NCON_GB }, { "cgb", NCON_GB },
    { "snes", NCON_SNES }, { "sfc", NCON_SNES }, { "super nintendo", NCON_SNES }, { "super famicom", NCON_SNES },
    { "ti-99", NCON_TI }, { "ti99", NCON_TI }, { "ti994a", NCON_TI }, { "ti-994a", NCON_TI }, { "ti99_4a", NCON_TI },
    { "ti-99_4a", NCON_TI }, { "ti-99-4a", NCON_TI }, { "ti99-4a", NCON_TI },
    { "atari2600", NCON_A26 }, { "atari 2600", NCON_A26 }, { "atari-2600", NCON_A26 }, { "a2600", NCON_A26 },
    { "2600", NCON_A26 }, { "vcs", NCON_A26 }, { "atari vcs", NCON_A26 },
};

// The innermost folder of the path that says, -1 = none.
static int menuFolder(const char *path)
{
    int found = -1;
    for (const char *slash; (slash = strchr(path, '/')) != NULL; path = slash + 1)
    {
        for (int i = 0; i < (int)(sizeof(menuFolders) / sizeof(menuFolders[0])); i++)
        {
            if ((int)strlen(menuFolders[i].name) == slash - path && strncasecmp(path, menuFolders[i].name, (size_t)(slash - path)) == 0)
                found = i;
        }
    }
    return found;
}

// Is there a folder msx2 in this path?
static bool menuMsx2(const char *path)
{
    for (; path != NULL; path = strchr(path, '/') != NULL ? strchr(path, '/') + 1 : NULL)
    {
        if (strncasecmp(path, "msx2", 4) == 0 && path[4] == '/')
            return true;
    }
    return false;
}

// A disk image, as .mxd or as .dsk in a folder named msx2.
static bool menuIsDisk(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && (strcasecmp(dot, ".mxd") == 0 || (strcasecmp(dot, ".dsk") == 0 && menuMsx2(name)));
}

// A BASIC program.
static bool menuIsBas(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && strcasecmp(dot, ".bas") == 0;
}

// The firmware's own kind of a file (no plugin's).
static t_NabuConsole menuConsoleOwn(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (NabuXt_IsDisk(name))                            // .ima, .vfd; .img in a folder pc or dos: the PC.
        return NCON_XT;
    if (NabuAgi_File(name) == 0)                        // LOGDIR: an AGI game's folder.
        return NCON_AGI;
    if (NabuSci_IsMap(name))                            // RESOURCE.MAP: an SCI game's folder.
        return NCON_SCI;
    if (NabuAwe_IsGame(name))                           // BANK01 or MEMLIST.BIN: Another World's folder.
        return NCON_AWE;
    if (NabuDoom_IsGame(name))                          // A WAD: Doom.
        return NCON_DOOM;
    if (NabuWeb_IsPage(name))                           // .htm, .html, .url: the web browser.
        return NCON_WEB;
    if (NabuNative_IsApp(name))                         // .nap: a native RP2350 program.
        return NCON_NATIVE;
    if (NabuVideo_IsVideo(name))                        // .mpg, .nvid: the video player.
        return NCON_VIDEO;
    if (NabuText_IsText(name))                          // .txt and the like: the text viewer.
        return NCON_TEXT;
    if (NabuTi_IsFile(name, menuFolder(name) >= 0 && menuFolders[menuFolder(name)].con == NCON_TI))   // .ctg; in ti-99, .zip .bin .c .d .g
        return NCON_TI;
    if (dot != NULL && (strcasecmp(dot, ".rom") == 0 || strcasecmp(dot, ".bin") == 0) && menuFolder(name) >= 0)
        return menuFolders[menuFolder(name)].con;
    return dot == NULL ? NCON_NONE : strcasecmp(dot, ".mx2") == 0 || menuIsDisk(name) || (menuIsBas(name) && menuMsx2(name)) || (strcasecmp(dot, ".rom") == 0 && menuMsx2(name)) ? NCON_MSX2 : strcasecmp(dot, ".col") == 0 ? NCON_COLECO : strcasecmp(dot, ".sg") == 0 ? NCON_SG1000 :
           strcasecmp(dot, ".sms") == 0 ? NCON_SMS : strcasecmp(dot, ".gg") == 0 ? NCON_GG :
           strcasecmp(dot, ".nes") == 0 ? NCON_NES : strcasecmp(dot, ".pce") == 0 ? NCON_PCE : strcasecmp(dot, ".gb") == 0 || strcasecmp(dot, ".gbc") == 0 ? NCON_GB :
           strcasecmp(dot, ".sfc") == 0 || strcasecmp(dot, ".smc") == 0 ? NCON_SNES :
           strcasecmp(dot, ".vec") == 0 || strcasecmp(dot, ".gam") == 0 ? NCON_VEC : strcasecmp(dot, ".zip") == 0 ? NCON_GAL :
           strcasecmp(dot, ".d64") == 0 || strcasecmp(dot, ".t64") == 0 || strcasecmp(dot, ".prg") == 0 ? NCON_C64 :
           strcasecmp(dot, ".a26") == 0 ? NCON_A26 : NCON_NONE;
}

// The firmware's kinds by the names a plugin's manifest gives them (kind=).
static const char *menuKind(t_NabuConsole c)
{
    static const char *const kinds[] = {
        [NCON_COLECO] = "coleco", [NCON_SG1000] = "sg1000", [NCON_SMS] = "sms", [NCON_GG] = "gg", [NCON_MSX2] = "msx2",
        [NCON_NES] = "nes", [NCON_PCE] = "pce", [NCON_VEC] = "vectrex", [NCON_GAL] = "galaga", [NCON_AGI] = "agi",
        [NCON_SCI] = "sci", [NCON_GB] = "gb", [NCON_SNES] = "snes", [NCON_AWE] = "anotherworld", [NCON_DOOM] = "doom",
        [NCON_WEB] = "web", [NCON_VIDEO] = "video", [NCON_TI] = "ti99", [NCON_GAUNT] = "gauntlet", [NCON_C64] = "c64",
        [NCON_A26] = "a2600", [NCON_TEXT] = "text", [NCON_XT] = "pc",
    };
    return (unsigned)c < sizeof(kinds) / sizeof(kinds[0]) ? kinds[c] : NULL;
}

// The plugin that opens it, NULL if the firmware does: by its name or ending, else by what the menu takes it to
// be (not a zip's: what is in it decides, menuLoad).
static const char *menuPlugin(const char *name)
{
    const char *pl = NabuNative_PluginFor(name);
    if (pl != NULL)
        return pl;
    t_NabuConsole own = menuConsoleOwn(name);
    return own == NCON_GAL || own == NCON_NATIVE ? NULL : NabuNative_PluginForKind(menuKind(own), name);
}

// What opens it: a plugin in plugins/, else the firmware's own (NCON_NES and so on: menuNapOnly, none of it).
static t_NabuConsole menuConsole(const char *name)
{
    return menuPlugin(name) != NULL ? NCON_NATIVE : menuConsoleOwn(name);
}

// The kinds that have no driver in the firmware, only a .nap in plugins/ (src/drivers/NABU/Nabu<x>.c: built into it,
// of them the firmware has what tells the files apart). Its name, NULL: the firmware's own.
static const char *menuNapOnly(t_NabuConsole c)
{
    static const char *const naps[] = {
        [NCON_NES] = "nes", [NCON_PCE] = "pce", [NCON_VEC] = "vectrex", [NCON_GAL] = "galaga", [NCON_AGI] = "agi",
        [NCON_SCI] = "sci", [NCON_GB] = "gb", [NCON_SNES] = "snes", [NCON_AWE] = "awe", [NCON_DOOM] = "doom",
        [NCON_WEB] = "web", [NCON_VIDEO] = "video", [NCON_TI] = "ti99", [NCON_GAUNT] = "gauntlet", [NCON_C64] = "c64",
        [NCON_A26] = "a26", [NCON_XT] = "pc",
    };
    return (unsigned)c < sizeof(naps) / sizeof(naps[0]) ? naps[c] : NULL;
}

// Its plugin is not there: false, and which one it is.
static bool menuNeedsNap(t_NabuConsole c)
{
    static char text[40];
    snprintf(text, sizeof(text), "Needs %s.nap in plugins/", menuNapOnly(c));
    menu->err = text;
    return false;
}

static bool menuIsBin(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && strcasecmp(dot, ".bin") == 0;
}

static bool menuIsRomSize(uint32_t size)
{
    return size == NABU_ROM_MIN_SIZE || size == NABU_ROM_MAX_SIZE;
}

static bool menuIsImage(const char *name)
{
    const char *dot = strrchr(name, '.');
    return menuConsole(name) != NCON_NONE || menuIsBas(name) || NabuDisk_IsImage(name) ||
           (dot != NULL && (menuIsNabu(name) || menuIsRom(name) || strcasecmp(dot, ".pak") == 0));
}

// A .nabu has to fit in RAM, a .pak in the adapter's buffer.
static uint32_t menuMaxSize(const char *name)
{
    if (menuIsDisk(name) || NabuDisk_IsImage(name) || NabuDoom_IsGame(name) || NabuWeb_IsPage(name) || NabuVideo_IsVideo(name) || menuConsole(name) == NCON_NATIVE || NabuXt_IsDisk(name))      // Read from the card as it goes.
        return 0x7FFFFFFF;
    if (menuConsole(name) == NCON_MSX2)
        return NMSX2_FILE_MAX;                          // Over NMSX2_CART_MAX, packed.
    if (menuConsole(name) != NCON_NONE)
        return NCON_FILE_MAX(menuConsole(name));
    return menuIsNabu(name) ? NABU_LOAD_MAX : menuIsRom(name) ? NMSX_CART_MAX : NABU_IMAGE_BUF_SIZE;
}

// Six hex digits: one segment of a set.
static bool menuIsSegment(const char *path)
{
    const char *base = strrchr(path, '/');
    base = base != NULL ? base + 1 : path;
    for (int i = 0; i < 6; i++)
    {
        if (!isxdigit((unsigned char)base[i]))
            return false;
    }
    return base[6] == '.';
}

#include "NabuMenuList.inl"

static void menuJoin(char *out, const char *dir, const char *name)
{
    // Both lengths were checked when the entry was listed.
    size_t n = strlen(dir);
    memcpy(out, dir, n);
    if (n > 0)
        out[n++] = '/';
    strcpy(&out[n], name);
}

// Put the cursor on an entry, with as little scrolling as possible.
static void menuCursor(uint16_t i, uint16_t top)
{
    menu->sel = i;
    menu->top = 0;
    if (i >= top && i < top + NMENU_ROWS)               // As it was on the screen.
        menu->top = top;
    else if (i >= NMENU_ROWS)
        menu->top = i - NMENU_ROWS / 2;
    if (menu->count <= NMENU_ROWS)
        menu->top = 0;
    else if (menu->top > menu->count - NMENU_ROWS)
        menu->top = menu->count - NMENU_ROWS;
    strcpy(menu->selName, menuName(i));
}

// The first entry from there on, and around, that starts with that. -1: none.
static int menuFindFrom(uint16_t from, const char *text, size_t len)
{
    for (uint16_t n = 0; n < menu->count; n++)
    {
        uint16_t i = (from + n) % menu->count;
        if (menuType(i) != NMENU_ENT_PARENT && strncasecmp(menuName(i), text, len) == 0)
            return i;
    }
    return -1;
}

// A key in the browser: more of a name, or the next one with that letter.
static void menuFind(char key)
{
    uint64_t now = time_us_64();
    size_t   len = strlen(menu->find);
    int      at;

    if (menu->count == 0)
        return;
    if (now - menu->findTime > NMENU_FIND_US)
        len = 0;
    if (len == sizeof(menu->find) - 1)
        return;
    menu->findTime      = now;
    menu->find[len]     = key;
    menu->find[len + 1] = '\0';
    at = menuFindFrom(0, menu->find, len + 1);
    if (at >= 0 && len == 0 && strncasecmp(menuName(menu->sel), menu->find, 1) == 0)
        at = menuFindFrom((uint16_t)(menu->sel + 1), menu->find, 1);
    if (at < 0)                                         // No such name: without that key.
    {
        bool again = len == 1 && key == menu->find[0];
        menu->find[len] = '\0';
        if (again)                                      // But the same key twice is the next one.
            at = menuFindFrom((uint16_t)(menu->sel + 1), menu->find, 1);
    }
    if (at >= 0)
        menuCursor((uint16_t)at, menu->top);
}

// Put the cursor on an entry, or else on the first that is not "..".
static void menuSeek(const char *name)
{
    uint16_t top = menu->top;

    menu->find[0] = '\0';
    menu->sel = menu->count > 1 && menuType(0) == NMENU_ENT_PARENT ? 1 : 0;
    menu->top = 0;
    for (uint16_t i = 0; i < menu->count; i++)
    {
        if (strcasecmp(menuName(i), name) != 0)
            continue;
        menuCursor(i, top);
        return;
    }
    if (menu->count > 0)
        menuCursor(menu->sel, 0);
    else
        menu->selName[0] = '\0';
}

// Core 0 has a small stack: its buffers are static.
static char jobName[NMENU_PATH_LEN];
static char jobBuf[512];

static bool menuRomByName(const char *name)
{
    return strcasecmp(name, NMENU_ROM_CFG) == 0 || strcasecmp(name, "reva") == 0 || strcasecmp(name, "ver14p") == 0;
}

// The physical devices: their names in menu.cfg (boot=), on the screen.
static const char *const menuPhysCfg[3]   = {"floppy", "harddisk", "romwbw"};
static const char *const menuPhysTitle[3] = {"Floppy", "Hard Drive", "RomWBW card"};

static bool menuIsPhys(uint8_t type)
{
    return type >= NMENU_BOOT_FLOPPY && type <= NMENU_BOOT_ROMWBW;
}

static uint8_t menuPhysByName(const char *name)
{
    for (int i = 0; i < 3; i++)
        if (strcasecmp(name, menuPhysCfg[i]) == 0)
            return (uint8_t)(NMENU_BOOT_FLOPPY + i);
    return NMENU_BOOT_NONE;
}

static void menuFavRead(void);
static bool menuFavWrite(void);

static void menuReadCfg(void)
{
    char    *buf = jobBuf;
    uint8_t *p = (uint8_t *)buf;

    menuFavRead();
    menu->cfgRead = true;
    menuJoin(jobName, menu->startDir, "menu.cfg");
    int len = ESP_readFile(jobName, NULL, NULL, NULL, &p, sizeof(jobBuf) - 1, false, 0);
    if (len <= 0)
        return;
    if (len > (int)sizeof(jobBuf) - 1)
        len = sizeof(jobBuf) - 1;
    buf[len] = '\0';

    for (char *line = strtok(buf, "\r\n"); line != NULL; line = strtok(NULL, "\r\n"))
    {
        if (strncasecmp(line, "timeout=", 8) == 0)
        {
            int t = atoi(line + 8);
            menu->timeout = strcasecmp(line + 8, "instant") == 0 ? NMENU_INSTANT : t < 0 ? 0 : t == NMENU_INSTANT ? 2 : t > 99 ? 99 : t;
        }
        else if (strncasecmp(line, "columns=", 8) == 0)
        {
            menu->cols = atoi(line + 8) == 80 ? 80 : 40;
        }
        else if (strncasecmp(line, "saver=", 6) == 0 && strlen(line + 6) < NMENU_NAME_LEN && strchr(line + 6, '/') == NULL)
            strcpy(menu->saver, line + 6);
        else if (strncasecmp(line, "moonsound=", 10) == 0)
            menu->moon = atoi(line + 10) != 0;
        else if (strncasecmp(line, "nabuspeed=", 10) == 0)
            menu->nabuMax = strcasecmp(line + 10, "max") == 0;
        else if (strncasecmp(line, "msxspeed=", 9) == 0)
            menu->msxCpu = strcasecmp(line + 9, "max") == 0 ? 0 : atoi(line + 9) >= 2 && atoi(line + 9) <= 4 ? (uint8_t)atoi(line + 9) : 1;
        else if (strncasecmp(line, "msxpicture=", 11) == 0)
            NabuMSX_SetCard(strcasecmp(line + 11, "picoz80") != 0);
        else if (strncasecmp(line, "msxvdp=", 7) == 0)
            menu->msxVdp = strcasecmp(line + 7, "instant") == 0 ? 0 : atoi(line + 7) == 2 || atoi(line + 7) == 4 || atoi(line + 7) == 8 ? (uint8_t)atoi(line + 7) : 1;
        else if (strncasecmp(line, "saverwait=", 10) == 0)
        {
            int m = atoi(line + 10);
            menu->saverMin = line[strlen(line) - 1] == 's' || line[strlen(line) - 1] == 'S' ? 0 : m < 1 ? 1 : m > 99 ? 99 : m;
        }
        else if (strncasecmp(line, "floppy=", 7) == 0 && strlen(line + 7) < NMENU_PATH_LEN)
            NabuDisk_SetPath(menuCpu, NDISK_A, line + 7);
        else if (strncasecmp(line, "floppyb=", 8) == 0 && strlen(line + 8) < NMENU_PATH_LEN)
            NabuDisk_SetPath(menuCpu, NDISK_B, line + 8);
        else if (strncasecmp(line, "hard=", 5) == 0 && strlen(line + 5) < NMENU_PATH_LEN)
            NabuDisk_SetPath(menuCpu, NDISK_HARD, line + 5);
        else if (strncasecmp(line, "at=/", 4) == 0 && strlen(line + 4) < NMENU_PATH_LEN)
        {
            strcpy(menu->savedAt, line + 4);
        }
        else if (strcasecmp(line, "boot=hcca") == 0)
        {
            menu->lastType = NMENU_BOOT_HCCA;
        }
        else if (strncasecmp(line, "boot=", 5) == 0 && menuPhysByName(line + 5) != NMENU_BOOT_NONE)
        {
            menu->lastType = menuPhysByName(line + 5);
        }
        else if (strncasecmp(line, "boot=", 5) == 0 && menuRomByName(line + 5))
        {
            menu->lastType = NMENU_BOOT_ROM;
        }
        else if (strncasecmp(line, "boot=", 5) == 0 && menuIsImage(line + 5) && strlen(line + 5) < NMENU_PATH_LEN)
        {
            menu->lastType = NMENU_BOOT_FILE;
            snprintf(menu->lastPath, sizeof(menu->lastPath), "%s", line + 5);
        }
    }
}

// menu.cfg as it is now. Only once the old file has been read: a timeout set by hand must survive.
static void menuWriteCfg(void)
{
    if (!menu->cfgRead)
        return;
    menuJoin(jobName, menu->startDir, "menu.cfg");
    int n = menu->timeout == NMENU_INSTANT ? snprintf(jobBuf, sizeof(jobBuf), "timeout=instant\r\n") : snprintf(jobBuf, sizeof(jobBuf), "timeout=%u\r\n", menu->timeout);
    if (menu->lastType != NMENU_BOOT_NONE)
        n += snprintf(jobBuf + n, sizeof(jobBuf) - n, "boot=%s\r\n",
                      menu->lastType == NMENU_BOOT_HCCA ? "hcca" : menuIsPhys(menu->lastType) ? menuPhysCfg[menu->lastType - NMENU_BOOT_FLOPPY] :
                      menu->lastType >= NMENU_BOOT_ROM ? NMENU_ROM_CFG : menu->lastPath);
    n += snprintf(jobBuf + n, sizeof(jobBuf) - n, "at=/%s\r\ncolumns=%u\r\n", menu->savedAt, menu->cols == 80 ? 80 : 40);
    if (menu->saver[0] != '\0' && n < (int)sizeof(jobBuf))
        n += snprintf(jobBuf + n, sizeof(jobBuf) - n, "saver=%s\r\n", menu->saver);
    if (!menu->moon && n < (int)sizeof(jobBuf))
        n += snprintf(jobBuf + n, sizeof(jobBuf) - n, "moonsound=0\r\n");
    if (menu->nabuMax && n < (int)sizeof(jobBuf))
        n += snprintf(jobBuf + n, sizeof(jobBuf) - n, "nabuspeed=max\r\n");
    if (menu->msxCpu != 1 && n < (int)sizeof(jobBuf))
        n += menu->msxCpu == 0 ? snprintf(jobBuf + n, sizeof(jobBuf) - n, "msxspeed=max\r\n") : snprintf(jobBuf + n, sizeof(jobBuf) - n, "msxspeed=%u\r\n", menu->msxCpu);
    if (!NabuMSX_Card() && n < (int)sizeof(jobBuf))
        n += snprintf(jobBuf + n, sizeof(jobBuf) - n, "msxpicture=picoz80\r\n");
    if (menu->msxVdp != 1 && n < (int)sizeof(jobBuf))
        n += menu->msxVdp == 0 ? snprintf(jobBuf + n, sizeof(jobBuf) - n, "msxvdp=instant\r\n") : snprintf(jobBuf + n, sizeof(jobBuf) - n, "msxvdp=%u\r\n", menu->msxVdp);
    if (menu->saverMin != NMENU_DEF_SAVER_MIN && n < (int)sizeof(jobBuf))
        n += snprintf(jobBuf + n, sizeof(jobBuf) - n, menu->saverMin == 0 ? "saverwait=30s\r\n" : "saverwait=%u\r\n", menu->saverMin);
    static const char *const keys[NDISK_DRIVES] = {"floppy", "floppyb", "hard"};
    for (int i = 0; i < NDISK_DRIVES && n < (int)sizeof(jobBuf); i++)
        if (NabuDisk_Path(menuCpu, i)[0] != '\0')
            n += snprintf(jobBuf + n, sizeof(jobBuf) - n, "%s=%s\r\n", keys[i], NabuDisk_Path(menuCpu, i));
    if (n >= (int)sizeof(jobBuf))
        n = sizeof(jobBuf) - 1;
    if (!ESP_writeFile(jobName, (uint8_t *)jobBuf, n))
        debugf("NabuMenu: cannot write '%s'\r\n", jobName);
}

static bool menuIsNet(const char *path)
{
    size_t n = strlen(NNET_DIR);
    return strncasecmp(path, NNET_DIR, n) == 0 && path[n] == '/' && NabuNet_Has(path);
}

static void menuSaveChoice(void)
{
    if (menu->choice == NMENU_BOOT_FILE && menuIsNet(menu->choicePath))
        return;                                         // Gone when it ends.
    static char at[NMENU_PATH_LEN];

    if (menu->opened && strlen(menu->dir) + 1 + strlen(menu->selName) < sizeof(at))
        menuJoin(at, menu->dir, menu->selName);
    else
        strcpy(at, menu->savedAt);
    if (menu->lastType == menu->choice && strcmp(menu->savedAt, at) == 0 &&
        (menu->choice != NMENU_BOOT_FILE || strcmp(menu->lastPath, menu->choicePath) == 0))
        return;
    menu->lastType = menu->choice;
    snprintf(menu->lastPath, sizeof(menu->lastPath), "%s", menu->choicePath);

    if (!menu->cfgRead)
        return;
    strcpy(menu->savedAt, at);
    menuWriteCfg();
}

// A BIOS on the card: in plugins/coleco/ or plugins/msx/ of the start directory, in that, or at the root.
static bool menuBiosTo(const char *name, uint8_t *to, int size)
{
    for (int i = 0; i < 3; i++)
    {
        uint8_t *p = to;
        menuJoin(jobName, i < 2 ? menu->startDir : "", i > 0 ? name : name[0] == 'c' ? "plugins/coleco/" : "plugins/msx/");
        if (i == 0)
            strcat(jobName, name);
        if (ESP_readFile(jobName, NULL, NULL, NULL, &p, size, false, 0) == size)
            return true;
    }
    return false;
}

static bool menuBios(const char *name, int size)
{
    return menuBiosTo(name, NMSX_BIOS(menuCpu), size);
}

// What can be booted from a zip: not a disk or a .bas, they are read from the card, nor a zip.
static bool menuZipKind(const char *name, uint32_t size)
{
    t_NabuConsole c = menuConsoleOwn(name);             // In a zip: the firmware's (a plugin reads its own file).
    if (c == NCON_AGI || c == NCON_SCI || c == NCON_AWE || c == NCON_DOOM || c == NCON_WEB || c == NCON_VIDEO || c == NCON_NATIVE || c == NCON_TEXT || c == NCON_XT || c == NCON_TI || c == NCON_GAL || menuIsDisk(name) || menuIsBas(name))
        return false;
    if (menuIsBin(name) && !menuIsRomSize(size) && menuFolder(name) < 0)      // As in a folder: a NABU IPL.
        return false;
    return c != NCON_NONE || menuIsNabu(name) || menuIsRom(name);
}

// A plugin that takes what the menu found the file to be (kind=), if there is one: the .nap, then the file, at
// NMSX_CART, as for one it opens by its name.
static bool menuToPlugin(const char *kind)
{
    const char *plugin = NabuNative_PluginForKind(kind, menu->choicePath);
    if (plugin == NULL)
        return false;
    char *to = (char *)NMSX_CART(menuCpu);
    int   n  = snprintf(to, NMENU_PATH_LEN, "%s", plugin);
    snprintf(to + n + 1, NMENU_PATH_LEN, "%s", menu->choicePath);
    menu->plugin = true;
    menu->conLen = 1;
    return true;
}

// The one game in the zip at *p, unpacked to where its kind is read to. path: its name in the zip's folder.
// "" = there is none.
static const char *menuZipGame(uint8_t **p, int *size, char *path)
{
    const uint8_t *zip = *p, *found = NULL;
    uint32_t       zsize = (uint32_t)*size;
    int            files, games = 0;
    const uint8_t *dir = zipDir(zip, zsize, &files);
    const char    *slash = strrchr(menu->choicePath, '/');
    int            head = slash != NULL ? (int)(slash - menu->choicePath) + 1 : 0;
    static char    name[NMENU_PATH_LEN];

    for (int i = 0; dir != NULL && i < files && dir + 46 <= zip + zsize && zip32(dir) == 0x02014B50; i++)
    {
        int len = dir[28] | (dir[29] << 8), base = 0;
        if (dir + 46 + len > zip + zsize)
            break;
        for (int k = 0; k < len; k++)
        {
            if (dir[46 + k] == '/')
                base = k + 1;
        }
        if (len > base && head + len - base < (int)sizeof(name))
        {
            snprintf(name, sizeof(name), "%.*s%.*s", head, menu->choicePath, len - base, (const char *)dir + 46 + base);
            if (menuZipKind(name, zip32(dir + 24)) && games++ == 0)
            {
                found = dir;
                strcpy(path, name);
            }
        }
        dir += 46 + len + (dir[30] | (dir[31] << 8)) + (dir[32] | (dir[33] << 8));
    }
    if (games == 0)
        return "";
    if (games > 1)
        return "More than one game in the zip";

    uint32_t want = zip32(found + 24), crc = zip32(found + 16);
    // From the network adapter: the zip is the lowest of what was fetched (NabuNet_Last), the rest stays.
    uint8_t *end = NabuNet_Base() == zip ? (uint8_t *)zip + ((zsize + 63) & ~63u) : NULL;
    // Its plugin's: unpacked as for the firmware's driver, then up to the top of the plugins' PSRAM, the plugin's
    // memory below it (NabuNative_SetFile).
    uint8_t *at = !menuIsNabu(path) && menuPlugin(path) != NULL && want > 0 && want <= NCON_FILE_MAX(menuConsoleOwn(path)) ?
                  NabuNative_FileAt(menuCpu, want, end) : NULL;
    uint8_t *to   = menuIsNabu(path) ? &menuCpu->_z80PSRAM->RAM[NABU_HCCA_BANK * MEMORY_PAGE_SIZE] : NCON_FILE(menuCpu, menuConsoleOwn(path));
    uint8_t *top  = end != NULL ? (uint8_t *)zip : &menuCpu->_z80PSRAM->RAM[MEMORY_PAGE_BANKS * MEMORY_PAGE_SIZE] - ((zsize + 3) & ~3u);
    if (want == 0 || want > (menuConsoleOwn(path) != NCON_NONE ? NCON_FILE_MAX(menuConsoleOwn(path)) : menuMaxSize(path)))
        return "The game in it is too big";
    if (to + want > top + zsize)                        // Over the zip's end: zipInflate sees that it is read first.
        return "Zip too big to unpack";
    memmove(top, zip, zsize);                           // Out of the way of the game.
    if (end != NULL)
        NabuNet_Drop(menu->choicePath);                 // Its memory is used from here.
    if (!zipRead(top, zsize, "", crc, to, want))
        return "Cannot unpack the zip";
    if (at != NULL)
    {
        memmove(at, to, want);
        to = at;
        menu->zipPlugin = true;
    }
    *p    = to;
    *size = (int)want;
    return NULL;
}

// The MSX2's speeds, in the Settings' order: the Z80's 1-4 times or max (0), the VDP's commands 1-8 times or at once.
static const uint8_t menuSpeeds[2][5] = { { 1, 2, 3, 4, 0 }, { 1, 2, 4, 8, 0 } };

static void __attribute__((noinline)) menuSetStep(bool vdp, bool up)
{
    uint8_t *v = vdp ? &menu->msxVdp : &menu->msxCpu;
    int      i = 0;
    while (i < 4 && menuSpeeds[vdp][i] != *v)
        i++;
    i = up ? (i + 1) % 5 : (i + 4) % 5;
    *v = menuSpeeds[vdp][i];
}

// The Settings' rows 6-8 (the menu asks, row 0-2), as the menu shows them.
static void menuPut(const char *s, int max, bool path);
static int  menuCols(void);

static void __attribute__((noinline)) menuSetText(int row)
{
    char text[40];
    menu->streamLen = menu->streamPos = 0;
    if (row == 0)
        snprintf(text, sizeof(text), " 6  FM sound: %s", menu->moon ? "on" : "off");
    else if (row == 1)
        snprintf(text, sizeof(text), menu->msxCpu == 0 ? " 7  MSX2 speed: max" : " 7  MSX2 speed: x%u", menu->msxCpu);
    else
        snprintf(text, sizeof(text), menu->msxVdp == 0 ? " 8  MSX2 VDP: instant" : " 8  MSX2 VDP: x%u", menu->msxVdp);
    menuPut(text, menuCols() - 2, false);
}

// "[turbo]" in a file's name, any case.
static bool __attribute__((noinline)) menuHasTurbo(const char *path)
{
    for (; *path != '\0'; path++)
        if (strncasecmp(path, "[turbo]", 7) == 0)
            return true;
    return false;
}

// A NABU ROM that is to have the NABU's own RAM: "ramtest" (2: checked first) or "[real]" (1) in its name, any case.
static int __attribute__((noinline)) menuWantsRealRam(const char *path)
{
    const char *name = strrchr(path, '/');
    for (name = name != NULL ? name + 1 : path; *name != '\0'; name++)
        if (strncasecmp(name, "ramtest", 7) == 0)
            return 2;
        else if (strncasecmp(name, "[real]", 6) == 0)
            return 1;
    return 0;
}

// The file must still be there, and not be too big. A .nabu is read whole, for the fast boot, and so is a ROM.
static bool menuCheckFile(void)
{
    const char *path = menu->gamePath;
    strcpy(menu->gamePath, menu->choicePath);
    if (menuIsNet(path) && strcasecmp(path, NNET_PROGRAM) != 0)
        NabuNet_Last(path);
    else
        NabuNet_Clear(NNET_ANY);                        // What an earlier one needed.
    bool     fast = menuIsNabu(path);
    t_NabuConsole console = menuConsole(path);
    bool     rom  = menuIsRom(path) || console != NCON_NONE;
    uint8_t *p    = rom ? NCON_FILE(menuCpu, console) : fast ? &menuCpu->_z80PSRAM->RAM[NABU_HCCA_BANK * MEMORY_PAGE_SIZE] : (uint8_t *)jobBuf;

    NabuMSX_SetDisk(false, false);
    NabuMSX_SetBasic(0);
    NabuMSX_SetMoon(menu->moon);
    menu->turbo = menuHasTurbo(path);
    if (menu->turbo)                                    // This one fast, whatever menu.cfg says.
        NabuMSX_SetSpeed(0, 0);
    else
        NabuMSX_SetSpeed(menu->msxCpu, menu->msxVdp);
    menu->plugin = false;
    menu->zipPlugin = false;
    NabuNative_SetFile(NULL, 0);
    if (console != NCON_GAL && menuNapOnly(console) != NULL)      // (A zip: by what is in it.)
        return menuNeedsNap(console);
    if (NabuDisk_IsImage(path) && console != NCON_NATIVE)   // (A plugin's: its own.)
    {
        char        old[NDISK_DRIVES][NMENU_PATH_LEN];  // Core 0's stack: 336 bytes
        int         drive = NabuDisk_IsHard(path) ? NDISK_HARD : NDISK_A;
        for (int i = 0; i < NDISK_DRIVES; i++)
            snprintf(old[i], NMENU_PATH_LEN, "%s", NabuDisk_Path(menuCpu, i));
        NabuDisk_SetPath(menuCpu, drive, path);
        menu->err = NabuDisk_Mount(menuCpu);
        if (menu->err != NULL)
        {
            for (int i = 0; i < NDISK_DRIVES; i++)      // The others alone, then.
                if (i != drive)
                    NabuDisk_SetPath(menuCpu, i, "");
            if (NabuDisk_Mount(menuCpu) == NULL)
            {
                menu->disk = drive == NDISK_HARD ? 2 : 1;
                menu->err  = NULL;
                return true;
            }
            for (int i = 0; i < NDISK_DRIVES; i++)
                NabuDisk_SetPath(menuCpu, i, old[i]);
            return false;
        }
        menu->disk = drive == NDISK_HARD ? 2 : 1;
        return true;
    }
    if (console == NCON_NATIVE)                         // The .nap, then the file a plugin opens ("" = none).
    {
        const char *plugin = menuPlugin(menu->choicePath);
        char       *to = (char *)NMSX_CART(menuCpu);
        int         n  = snprintf(to, NMENU_PATH_LEN, "%s", plugin != NULL ? plugin : menu->choicePath);
        snprintf(to + n + 1, NMENU_PATH_LEN, "%s", plugin != NULL ? menu->choicePath : "");
        menu->conLen = 1;
        return true;
    }
    if (menuIsDisk(menu->choicePath))
    {
        bool nextor = true;                             // Nextor's ROM if it is there, but not for SymbOS.
        menu->err = NabuMsx2Disk_Check(menuCpu, menu->choicePath, NMSX_CART(menuCpu), &nextor);
        if (menu->err == NULL && nextor && !menuBiosTo("nextor.rom", NMSX_CART(menuCpu), NMSX2_NEXTOR_SIZE))
        {
            nextor    = false;
            menu->err = NabuMsx2Disk_Check(menuCpu, menu->choicePath, NMSX_CART(menuCpu), &nextor);
        }
        if (menu->err != NULL)
            return false;
        menu->ownBios = menuBios("msx2.rom", NMSX_BIOS_SIZE) && menuBiosTo("msx2ext.rom", NMSX2_SUB(menuCpu), NMSX2_SUB_SIZE);
        menu->conLen  = nextor ? NMSX2_NEXTOR_SIZE : NMSX2_DISK_CART;
        NabuMSX_SetDisk(true, nextor);
        return true;
    }
    if (menuIsBas(menu->choicePath))
    {
        bool     two = console == NCON_MSX2;
        uint8_t *b   = NMSX_BAS(menuCpu);
        int      len = ESP_readFile(menu->choicePath, NULL, NULL, NULL, &b, NMSX_BAS_MAX, false, 0);
        if (len <= 0 || len >= NMSX_BAS_MAX)
        {
            menu->err = len <= 0 ? "File not found" : "File too big (64K limit)";
            return false;
        }
        menu->ownBios = two ? menuBios("msx2.rom", NMSX_BIOS_SIZE) && menuBiosTo("msx2ext.rom", NMSX2_SUB(menuCpu), NMSX2_SUB_SIZE)
                            : menuBios("msxbios.rom", NMSX_BIOS_SIZE);
        if (!menu->ownBios)
        {
            menu->err = two ? "BASIC needs msx2.rom, msx2ext.rom" : "BASIC needs msxbios.rom";
            return false;
        }
        memset(NMSX_CART(menuCpu), 0xFF, 0x4000);
        memcpy(NMSX_CART(menuCpu), nabuMsxBas, sizeof(nabuMsxBas));
        NabuMSX_SetBasic((uint32_t)len);
        if (two)
            menu->conLen = 0x4000;
        else
            menu->msxLen = 0x4000;
        return true;
    }
    if (console == NCON_MSX2)                           // Over 4M: an ASCII16-X's, up to 8M, kept packed.
    {
        int whole = ESP_readFile(menu->choicePath, NULL, NULL, NULL, &p, 32, false, 0);
        if (whole > (int)NMSX2_CART_MAX)
        {
            const char *why = NabuMSX_LoadBig(menuCpu, menu->choicePath, (uint32_t)whole);
            if (why != NULL)
            {
                menu->err = why;
                return false;
            }
            menu->ownBios = menuBios("msx2.rom", NMSX_BIOS_SIZE) && menuBiosTo("msx2ext.rom", NMSX2_SUB(menuCpu), NMSX2_SUB_SIZE);
            menu->conLen  = (uint32_t)whole;
            return true;
        }
    }
    uint32_t       netSize = 0;
    const uint8_t *netZip  = console == NCON_GAL && NabuNet_Has(path) ? NabuNet_Find(path, &netSize) : NULL;
    if (netZip != NULL)
        p = (uint8_t *)netZip;                          // Where it is: its plugin reads it again.
    int size = netZip != NULL ? (int)netSize : ESP_readFile(menu->choicePath, NULL, NULL, NULL, &p, rom ? (int)NCON_FILE_MAX(console) : fast ? NABU_IMAGE_BUF_SIZE : sizeof(jobBuf), false, 0);
    if (size <= 0)
    {
        menu->err = "File not found";
        return false;
    }
    if ((uint32_t)size > menuMaxSize(menu->choicePath))
    {
        menu->err = console == NCON_PCE ? "File too big (2560K limit)" : console == NCON_MSX2 ? "File too big (8M limit)" : console == NCON_GB || console == NCON_SNES ? "File too big (4M limit)" : console == NCON_GAL ? "Zip too big (4352K limit)" : NCON_IS_FREE(console) ? "File too big (1M limit)" : rom ? "File too big (512K limit)" : fast ? "File too big (58K limit)" : "File too big (128K limit)";
        return false;
    }
    if (console == NCON_GAL && NabuAgi_InZip(p, (uint32_t)size))
        return menuToPlugin("agi") || menuNeedsNap(NCON_AGI);
    if (console == NCON_GAL)                            // Galaga, or one game of another kind.
    {
        static char text[40];
        int         files;
        if (zipDir(p, (uint32_t)size, &files) == NULL)
        {
            menu->err = "Not a zip of Galaga or an AGI game";
            return false;
        }
        const char *gn = (uint32_t)size <= NGAUNT_ZIP_MAX ? NabuGaunt_Load(p, (uint32_t)size, NGAUNT_IMG(menuCpu)) : "";
        if (gn == NULL)
            return menuToPlugin("gauntlet") || menuNeedsNap(NCON_GAUNT);
        if (gn[0] != '\0')                              // Part of Gauntlet.
        {
            snprintf(text, sizeof(text), "%s is not in it", gn);
            menu->err = text;
            return false;
        }
        const char *no = NabuGal_Load(p, size, NMSX_BIOS(menuCpu));
        if (no == NULL)
            return menuToPlugin("galaga") || menuNeedsNap(NCON_GAL);
        const char *why = no[0] != '\0' ? "" : menuZipGame(&p, &size, menu->gamePath);   // Else part of Galaga.
        if (why != NULL && why[0] == '\0')
        {
            if (no[0] == '\0')
                strcpy(text, "Not Galaga or an AGI game");
            else
                snprintf(text, sizeof(text), "%s is not in it", no);
            menu->err = text;
            return false;
        }
        if (why != NULL)
        {
            menu->err = why;
            return false;
        }
        fast    = menuIsNabu(path);
        console = menuConsoleOwn(path);
        rom     = menuIsRom(path) || console != NCON_NONE;
        if (menuNapOnly(console) != NULL && !menu->zipPlugin)
        {
            if (menuPlugin(path) == NULL)
                return menuNeedsNap(console);
            menu->err = "Too big in a zip: unpack it";  // No room for the plugin below it (NabuNative_FileAt).
            return false;
        }
        debugf("NabuMenu: %s from the zip\r\n", strrchr(path, '/') != NULL ? strrchr(path, '/') + 1 : path);
    }
    if (console != NCON_NONE)
    {
        if (!NabuConsole_IsCart(console, p, size))
        {
            static char text[32];
            if (console == NCON_GB)
            {
                menu->err = NabuGb_Why(p, size);
                return false;
            }
            if (console == NCON_SNES)
            {
                menu->err = NabuSnes_Why(p, size);
                return false;
            }
            if (console == NCON_NES && NabuNes_Mapper(p, size) >= 0)
            {
                snprintf(text, sizeof(text), "Mapper %d is not supported", NabuNes_Mapper(p, size));
                menu->err = text;
                return false;
            }
            if (console == NCON_A26)
            {
                menu->err = NabuA26_Why(p, size);
                return false;
            }
            menu->err = console == NCON_C64 ? "Not a C64 disk, tape or program" : console == NCON_MSX2 ? "Not an MSX ROM" : console == NCON_NES ? "Not a NES cartridge" : console == NCON_PCE ? "Not a HuCard" : console == NCON_VEC ? "Not a Vectrex cartridge" : console == NCON_GAL ? "Not a zip of Galaga or an AGI game" : console == NCON_COLECO ? "Not a ColecoVision cartridge" : "Not a Sega cartridge";
            return false;
        }
        if (menu->zipPlugin)                            // Out of a zip, for its plugin: the .nap, then the zip's name
        {                                               // with the game's ending (its save's name, as the firmware's).
            static char named[NMENU_PATH_LEN];
            const char *zdot = strrchr(menu->choicePath, '.'), *gdot = strrchr(path, '.');
            int         zlen = zdot != NULL ? (int)(zdot - menu->choicePath) : (int)strlen(menu->choicePath);
            snprintf(named, sizeof(named), "%.*s%s", zlen, menu->choicePath, gdot != NULL ? gdot : "");
            char *to = (char *)NMSX_CART(menuCpu);
            int   n  = snprintf(to, NMENU_PATH_LEN, "%s", menuPlugin(path));
            snprintf(to + n + 1, NMENU_PATH_LEN, "%s", named);
            NabuNative_SetFile(p, (uint32_t)size);
            menu->plugin = true;
            menu->conLen = 1;
            debugf("NabuMenu: for its plugin, as %s\r\n", named);
            return true;
        }
        if (console == NCON_COLECO && !menuBios("coleco.rom", NCON_COLECO_BIOS_SIZE))
        {
            menu->err = "Needs coleco.rom in plugins/coleco/";
            return false;
        }
        if (console == NCON_MSX2)
            menu->ownBios = menuBios("msx2.rom", NMSX_BIOS_SIZE) && menuBiosTo("msx2ext.rom", NMSX2_SUB(menuCpu), NMSX2_SUB_SIZE);
        menu->conLen = size;
    }
    else if (rom && (!menuIsBin(path) || menuFolder(path) >= 0) && NabuMSX_IsCart(p, size, false))
    {
        menu->msxLen  = size;
        menu->ownBios = menuBios("msxbios.rom", NMSX_BIOS_SIZE);
    }
    else if (rom && menuIsRomSize(size))
    {
        menu->romLen = size;
    }
    else if (rom)
    {
        menu->err = "Not an MSX or NABU ROM";
        return false;
    }
    if (fast)
        menu->fastLen = size;
    return true;
}

// The directory it was in, or else the start directory, or the card's root.
static bool menuOpen(void)
{
    NabuNative_Scan(menu->startDir);                    // Each time: a plugin copied on may be new.
    if (menu->opened && menuList(menu->dir))
    {
        strcpy(jobBuf, menu->selName);
        menuSeek(jobBuf);
        return true;
    }
    strcpy(menu->newDir, menu->startDir);
    bool ok = menuList(menu->newDir);
    if (!ok && menu->newDir[0] != '\0')
    {
        menu->newDir[0] = '\0';                         // No such folder.
        ok = menuList(menu->newDir);
    }
    if (!ok)
    {
        menu->err = "SD card not ready";
        return false;
    }
    strcpy(menu->dir, menu->newDir);
    if (!menu->cfgRead)
        menuReadCfg();
    jobBuf[0] = '\0';
    if (!menu->opened && menu->savedAt[0] != '\0')
    {
        char  *slash = strrchr(menu->savedAt, '/');
        size_t len   = slash != NULL ? (size_t)(slash - menu->savedAt) : 0;
        memcpy(menu->newDir, menu->savedAt, len);
        menu->newDir[len] = '\0';
        if (strcmp(menu->newDir, menu->dir) != 0 && len < NMENU_DIR_LEN)
        {
            if (menuList(menu->newDir))
                strcpy(menu->dir, menu->newDir);
            else
                ok = menuList(menu->dir);
        }
        if (strcmp(menu->newDir, menu->dir) == 0)
            strcpy(jobBuf, slash != NULL ? slash + 1 : menu->savedAt);
    }
    if (!ok)
    {
        menu->err = "SD card not ready";
        return false;
    }
    menu->opened = true;
    menuSeek(jobBuf);
    return true;
}

// NAME.f18a.EXT: the F18A version of a screensaver.
static bool menuSaverF18A(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && dot - name > 5 && strncasecmp(dot - 5, ".f18a", 5) == 0;
}

// The screensavers in the folder (its first page of listing), each in turn as fn(name), its listing's order.
static void menuSaverEach(void (*fn)(const char *name))
{
    static char folder[NMENU_PATH_LEN] MENU_BUF, path[NMENU_PATH_LEN + NMENU_NAME_LEN] MENU_BUF;

    menuJoin(folder, menu->startDir, NMENU_SAVER_DIR);
    watchdog_update();
    if (ESP_readDirAt(folder, 0, menu->dirBuf, NMENU_DIRBUF_SIZE) <= 0)
        return;
    for (char *p = menu->dirBuf, *nl; *p != '\0' && (nl = strchr(p, '\n')) != NULL; p = nl + 1)
    {
        *nl = '\0';
        char *line = p, *name;
        while (*line == ' ')
            line++;
        strtoul(line, &name, 10);
        if (name == line || *name != ' ')
            continue;                                   // A folder, or not a file.
        name++;
        char *cr = strchr(name, '\r');
        if (cr != NULL)
            *cr = '\0';
        size_t len = strlen(name);
        snprintf(path, sizeof(path), "%s/%s", folder, name);
        if (len == 0 || len >= NMENU_NAME_LEN || name[0] == '.' || !menuIsImage(path) || menuConsoleOwn(path) == NCON_TEXT || menuConsoleOwn(path) == NCON_XT || menuSaverF18A(name))
            continue;
        fn(name);
    }
}

// Random or All: which of them (menuSaverPick), counted, and that one's name.
static int  saverCount, saverWant;
static char saverName[NMENU_NAME_LEN] MENU_BUF;
static void menuSaverTally(const char *name)
{
    if (saverCount++ == saverWant)
        strcpy(saverName, name);
}

// For Random or All (the job, Core 0): the one to boot, as choicePath. All: each in turn, ended by time.
static bool menuSaverPick(void)
{
    static char folder[NMENU_PATH_LEN] MENU_BUF;
    bool all = strcmp(menu->saver, NMENU_SAVER_ALL) == 0;

    saverCount = 0;
    saverWant  = -1;
    menuSaverEach(menuSaverTally);
    if (saverCount == 0)
    {
        menu->err = "No screensaver";
        return false;
    }
    int n = saverCount, k;
    if (all)
        k = menu->saverNext % n;
    else
    {
        uint64_t t = time_us_64();
        k = (int)((uint32_t)(t ^ (t >> 17) ^ (t >> 31)) % (uint32_t)n);
        if (n > 1 && k == menu->saverNext)              // Not the same one twice running.
            k = (k + 1) % n;
    }
    menu->saverNext  = (uint8_t)(all ? k + 1 : k);
    menu->saverTimed = all;
    saverCount = 0;
    saverWant  = k;
    menuSaverEach(menuSaverTally);
    menuJoin(folder, menu->startDir, NMENU_SAVER_DIR);
    snprintf(menu->choicePath, sizeof(menu->choicePath), "%s/%s", folder, saverName);
    debugf("NabuMenu: screensaver %s (%s, %d of %d)\r\n", menu->choicePath, all ? "all" : "random", k + 1, n);
    return true;
}

// The screensaver: the file after (dir 1) or before (-1) the one now, by name; after the last Random, then All,
// then none (and the other way). Only the folder's first page of listing.
static void menuSaverStep(int dir)
{
    static char folder[NMENU_PATH_LEN] MENU_BUF, best[NMENU_NAME_LEN] MENU_BUF, path[NMENU_PATH_LEN + NMENU_NAME_LEN] MENU_BUF;

    if (strcmp(menu->saver, NMENU_SAVER_ALL) == 0 || (menu->saver[0] == '\0' && dir < 0))
    {
        strcpy(menu->saver, menu->saver[0] == '\0' ? NMENU_SAVER_ALL : dir > 0 ? "" : NMENU_SAVER_RANDOM);
        return;
    }
    if (strcmp(menu->saver, NMENU_SAVER_RANDOM) == 0)
    {
        if (dir > 0)
        {
            strcpy(menu->saver, NMENU_SAVER_ALL);
            return;
        }
        menu->saver[0] = '\0';                         // The last file.
    }
    menuJoin(folder, menu->startDir, NMENU_SAVER_DIR);
    best[0] = '\0';
    watchdog_update();
    if (ESP_readDirAt(folder, 0, menu->dirBuf, NMENU_DIRBUF_SIZE) > 0)
    {
        for (char *p = menu->dirBuf, *nl; *p != '\0' && (nl = strchr(p, '\n')) != NULL; p = nl + 1)
        {
            *nl = '\0';
            char *line = p, *name;
            while (*line == ' ')
                line++;
            strtoul(line, &name, 10);
            if (name == line || *name != ' ')
                continue;                               // A folder, or not a file.
            name++;
            char *cr = strchr(name, '\r');
            if (cr != NULL)
                *cr = '\0';
            size_t len = strlen(name);
            snprintf(path, sizeof(path), "%s/%s", folder, name);
            if (len == 0 || len >= NMENU_NAME_LEN || name[0] == '.' || !menuIsImage(path) || menuConsoleOwn(path) == NCON_TEXT || menuConsoleOwn(path) == NCON_XT || menuSaverF18A(name))
                continue;
            int c = menu->saver[0] != '\0' ? strcasecmp(name, menu->saver) : dir;
            if (dir > 0 ? c <= 0 : c >= 0)
                continue;
            if (best[0] == '\0' || (dir > 0 ? strcasecmp(name, best) < 0 : strcasecmp(name, best) > 0))
                strcpy(best, name);
        }
    }
    strcpy(menu->saver, best[0] == '\0' && dir > 0 ? NMENU_SAVER_RANDOM : best);
}

// ---------------------------------------------------------------------------
// U on a .zip: its files into a folder named as it is, in the same folder (NAME-1, NAME-2, ... if there is one),
// with the folders in it. Its folders with nothing in them are not made. The zip, and each file of it as it is
// unpacked, have to fit in the PSRAM from where a cartridge goes (NCON_ZIP_MAX together).
// ---------------------------------------------------------------------------
static char menuUnzipPath[NMENU_PATH_LEN] MENU_BUF, menuUnzipDest[NMENU_PATH_LEN] MENU_BUF, menuUnzipFile[NMENU_PATH_LEN] MENU_BUF;

static uint32_t menuCrc32(const uint8_t *p, uint32_t n)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < n; i++)
    {
        crc ^= p[i];
        for (int k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

static bool menuUnzip(void)
{
    uint8_t *base = NMSX_CART(menuCpu);
    uint32_t zsize, s;
    bool     isDir;

    if (!ESP_fileSize(menuUnzipPath, &zsize, &isDir) || isDir)
    {
        menu->err = "Cannot read the zip";
        return false;
    }
    if (zsize + 0x10000 > NCON_ZIP_MAX)
    {
        menu->err = "The zip is too big to unpack";
        return false;
    }
    uint8_t *zip = base + ((NCON_ZIP_MAX - zsize) & ~3u), *p = zip;
    if (ESP_readFile(menuUnzipPath, NULL, NULL, NULL, &p, (int)zsize, false, 0) != (int)zsize)
    {
        menu->err = "Cannot read the zip";
        return false;
    }
    int            files;
    const uint8_t *d    = zipDir(zip, zsize, &files);
    uint32_t       room = (uint32_t)(zip - base);
    if (d == NULL)
    {
        menu->err = "Not a zip";
        return false;
    }

    const char *slash = strrchr(menuUnzipPath, '/'), *dot = strrchr(menuUnzipPath, '.');
    int         stem  = dot != NULL && (slash == NULL || dot > slash) ? (int)(dot - menuUnzipPath) : (int)strlen(menuUnzipPath);
    for (int n = 0; ; n++)
    {
        if (n == 100)
        {
            menu->err = "There are folders of that name";
            return false;
        }
        if (n == 0)
            snprintf(menuUnzipDest, sizeof(menuUnzipDest), "%.*s", stem, menuUnzipPath);
        else
            snprintf(menuUnzipDest, sizeof(menuUnzipDest), "%.*s-%d", stem, menuUnzipPath, n);
        if (!ESP_fileSize(menuUnzipDest, &s, &isDir))
            break;
    }

    int done = 0;
    for (int i = 0; i < files; i++)
    {
        if (d + 46 > zip + zsize || zip32(d) != 0x02014B50)
        {
            menu->err = "The zip is damaged";
            return false;
        }
        int      len    = d[28] | (d[29] << 8), method = d[10] | (d[11] << 8), flags = d[8] | (d[9] << 8);
        uint32_t packed = zip32(d + 20), size = zip32(d + 24), at = zip32(d + 42), crc = zip32(d + 16);
        const uint8_t *next = d + 46 + len + (d[30] | (d[31] << 8)) + (d[32] | (d[33] << 8));
        if (d + 46 + len > zip + zsize)
        {
            menu->err = "The zip is damaged";
            return false;
        }

        // Its name: '\' as '/'. A folder, and a name that would be out of the folder, are passed over.
        char  rel[NMENU_NAME_LEN * 2];
        bool  bad = len == 0 || len >= (int)sizeof(rel);
        for (int k = 0; !bad && k < len; k++)
        {
            char c = (char)d[46 + k];
            rel[k] = c == '\\' ? '/' : c;
            if (c == ':' || c < 0x20)
                bad = true;
        }
        if (!bad)
        {
            rel[len] = '\0';
            bad = rel[0] == '/' || rel[len - 1] == '/' || strcmp(rel, "..") == 0 || strncmp(rel, "../", 3) == 0 ||
                  strstr(rel, "/../") != NULL || (len >= 3 && strcmp(rel + len - 3, "/..") == 0);
        }
        d = next;
        if (bad)
            continue;
        if (flags & 1)
        {
            menu->err = "The zip has a password";
            return false;
        }
        if (method != 0 && method != 8)
        {
            menu->err = "The zip is packed in a way not known";
            return false;
        }
        if (size > room)
        {
            menu->err = "A file in the zip is too big";
            return false;
        }
        if ((size_t)snprintf(menuUnzipFile, sizeof(menuUnzipFile), "%s/%s", menuUnzipDest, rel) >= sizeof(menuUnzipFile))
        {
            menu->err = "A name in the zip is too long";
            return false;
        }
        if (at + 30 > zsize || zip32(zip + at) != 0x04034B50)
        {
            menu->err = "The zip is damaged";
            return false;
        }
        at += 30u + (zip[at + 26] | (zip[at + 27] << 8)) + (zip[at + 28] | (zip[at + 29] << 8));
        if (at > zsize || packed > zsize - at)
        {
            menu->err = "The zip is damaged";
            return false;
        }
        const uint8_t *data;
        if (method == 0)
        {
            if (packed != size)
            {
                menu->err = "The zip is damaged";
                return false;
            }
            data = zip + at;
        }
        else
        {
            if (!zipInflate(zip + at, packed, base, size))
            {
                menu->err = "Cannot unpack the zip";
                return false;
            }
            data = base;
        }
        if (menuCrc32(data, size) != crc)
        {
            menu->err = "The zip is damaged (CRC)";
            return false;
        }
        if (!ESP_writeFile(menuUnzipFile, (uint8_t *)data, (int)size))
        {
            menu->err = "Cannot write to the card";
            return false;
        }
        done++;
    }
    debugf("NabuMenu: unzipped %d files to %s\r\n", done, menuUnzipDest);
    if (done == 0)
    {
        menu->err = "Nothing in the zip";
        return false;
    }
    menuList(menu->dir);
    const char *leaf = strrchr(menuUnzipDest, '/');
    menuSeek(leaf != NULL ? leaf + 1 : menuUnzipDest);
    return true;
}

// The screensaver in menu->choicePath (in NMENU_SAVER_DIR, or Random, All: which one here), checked. Its F18A
// version, NAME.f18a.EXT, if there is one and an F18A or a PICO9918 to show it. Not saved as the last choice.
static bool menuSaverBoot(void)
{
    menu->saverTimed = false;
    if (menu->saver[0] == '*' && !menuSaverPick())
        return false;
    static char plain[NMENU_PATH_LEN];
    const char *dot = strrchr(menu->choicePath, '.'), *slash = strrchr(menu->choicePath, '/');
    if (menu->wide == 1 && dot != NULL && dot > slash && strlen(menu->choicePath) + 5 < sizeof(plain))
    {
        int at = (int)(dot - menu->choicePath);
        strcpy(plain, menu->choicePath);
        snprintf(menu->choicePath, sizeof(menu->choicePath), "%.*s.f18a%s", at, plain, plain + at);
        uint32_t size;                                  // There: menuCheckFile() does not look for some (a .nap).
        bool     isDir;
        if (ESP_fileSize(menu->choicePath, &size, &isDir) && !isDir && menuCheckFile())
            return true;
        strcpy(menu->choicePath, plain);
        menu->fastLen = menu->romLen = menu->msxLen = menu->conLen = 0;
        menu->disk    = 0;
    }
    return menuCheckFile();
}

// A file of the screensavers' folder. While it runs the video stays the NABU's (NabuMenu_SaverOn): else its relay
// clicks each time.
bool NabuMenu_SaverOn;

static bool menuIsSaver(const char *path)
{
    size_t n = strlen(menu->startDir);
    if (strncmp(path, menu->startDir, n) != 0)
        return false;
    path += n;
    if (n > 0 && *path++ != '/')
        return false;
    n = strlen(NMENU_SAVER_DIR);
    return strncasecmp(path, NMENU_SAVER_DIR, n) == 0 && path[n] == '/';
}

// The menu program (menu.nap): what it asked for (NabuMenu_Boot) and why that could not be, the path in the card's
// terms ("nabu/x.nabu").
static char napPath[NMENU_PATH_LEN] MENU_BUF;
static char napErr[64] MENU_BUF;

// One of NabuMenu_Boot's: armed as the menu's own choices are. False: menu->err says why.
static bool menuNapChoice(const char *want)
{
    menu->choice = NMENU_BOOT_FILE;
    if (want[0] != '*')
    {
        strcpy(menu->choicePath, want);
        if (!menuCheckFile())
            return false;
        menuSaveChoice();
        return true;
    }
    if (strcmp(want, "*hcca") == 0)
    {
        menu->choice = NMENU_BOOT_HCCA;
        menuSaveChoice();
        return true;
    }
    if (strncmp(want, "*rom", 4) == 0 && (want[4] == '\0' || isdigit((unsigned char)want[4])))
    {                                                   // (*rom0, *rom1: an older menu.nap's)
        menu->choice = NMENU_BOOT_ROM;
        menuSaveChoice();
        return true;
    }
    for (int i = 0; i < 3; i++)                         // *floppy, *harddisk, *romwbw: the physical ones.
    {
        if (strcmp(want + 1, menuPhysCfg[i]) != 0)
            continue;
        if ((menu->phys & (1 << i)) == 0)
        {
            menu->err = "Not found";
            return false;
        }
        menu->choice = (uint8_t)(NMENU_BOOT_FLOPPY + i);
        menuSaveChoice();
        return true;
    }
    if (strcmp(want, "*saver") == 0)
    {
        static char folder[NMENU_PATH_LEN] MENU_BUF;
        if (menu->saver[0] == '\0')
        {
            menu->err = "No screensaver";
            return false;
        }
        menuJoin(folder, menu->startDir, NMENU_SAVER_DIR);
        if (strlen(folder) + 1 + strlen(menu->saver) >= sizeof(menu->choicePath))
        {
            menu->err = "Name too long";
            return false;
        }
        snprintf(menu->choicePath, sizeof(menu->choicePath), "%s/%s", folder, menu->saver);
        debugf("NabuMenu: screensaver %s\r\n", menu->choicePath);
        return menuSaverBoot();
    }
    if (strcmp(want, "*last") == 0)
    {
        if (menu->lastType == NMENU_BOOT_NONE ||
            (menuIsPhys(menu->lastType) && (menu->phys & (1 << (menu->lastType - NMENU_BOOT_FLOPPY))) == 0))
        {
            menu->err = menu->lastType == NMENU_BOOT_NONE ? "Nothing booted yet" : "Not found";
            return false;
        }
        menu->choice = menu->lastType;
        strcpy(menu->choicePath, menu->lastType == NMENU_BOOT_FILE ? menu->lastPath : "");
        if (menu->choice == NMENU_BOOT_FILE && !menuCheckFile())
            return false;
        menuSaveChoice();
        return true;
    }
    menu->err = "Unknown choice";
    return false;
}

// Nothing got ready after all.
static void menuNotBooted(void)
{
    menu->fastLen = menu->romLen = menu->msxLen = menu->conLen = 0;
    menu->disk    = 0;
}

// Before any menu is seen: the next screensaver of All, or with timeout=instant the last choice, after power on or a
// reset. False: the menu.
static bool menuAtOnce(void)
{
    uint32_t size;
    bool     isDir, next = menu->saverAuto, due = menu->autoDue;

    menu->saverAuto = menu->autoDue = false;
    if (menu->napStop)
        return false;
    if (next && menu->saver[0] != '\0')
    {
        static char folder[NMENU_PATH_LEN];
        menuJoin(folder, menu->startDir, NMENU_SAVER_DIR);
        snprintf(menu->choicePath, sizeof(menu->choicePath), "%s/%s", folder, menu->saver);
        menu->choice = NMENU_BOOT_FILE;                 // (resume as it was: back into the browser after the last)
        if (menuSaverBoot())
            return true;
        menuNotBooted();
        return false;
    }
    if (!due || menu->timeout != NMENU_INSTANT)
        return false;
    menuJoin(jobName, menu->startDir, "menu.cfg");
    if (!ESP_fileSize(jobName, &size, &isDir) || isDir) // Deleted since it was read: as if there had never been one.
    {
        debugf("NabuMenu: no menu.cfg any more, the menu\r\n");
        menu->timeout  = NMENU_DEF_TIMEOUT;
        menu->lastType = NMENU_BOOT_NONE;
        return false;
    }
    if (menu->lastType == NMENU_BOOT_NONE ||
        (menuIsPhys(menu->lastType) && (menu->phys & (1 << (menu->lastType - NMENU_BOOT_FLOPPY))) == 0))
        return false;
    menu->choice = menu->lastType;
    strcpy(menu->choicePath, menu->lastType == NMENU_BOOT_FILE ? menu->lastPath : "");
    if (menu->choice == NMENU_BOOT_FILE && !menuCheckFile())
    {
        menuNotBooted();
        return false;
    }
    debugf("NabuMenu: instant autoboot\r\n");
    menu->autoWait = menu->autoGo = true;
    return true;
}

// NMENU_CMD_NAP's job: what menu.nap asked for, else menu.nap itself.
static bool menuNapJob(void)
{
    static char nap[NMENU_PATH_LEN] MENU_BUF;
    uint32_t    size;
    bool        isDir;

    menu->napRunning = false;
    menu->napRetry   = false;
    if (!ESP_fileSize(menu->startDir[0] != '\0' ? menu->startDir : "/", &size, &isDir))
    {
        menu->napRetry = true;                          // The card is not ready yet (at power on): asked again,
        menu->err      = "SD card not ready";           // a little later.
#ifndef NABU_HOST
        uint64_t t = time_us_64();
        while (time_us_64() - t < 200000)
            tight_loop_contents();
#endif
        return false;
    }
    if (!menu->cfgRead)
        menuReadCfg();
    NabuNative_Scan(menu->startDir);                    // Which plugins open what.
    if (menuAtOnce())
        return true;
    if (menu->napOff || menu->napSkip)                  // (menuNapStart: only for that)
    {
        menu->napSkip = false;
        menu->err     = "";
        return false;
    }
    if (napPath[0] != '\0')
    {
        strcpy(nap, napPath);
        napPath[0] = '\0';
        if (menuNapChoice(nap))
        {
            napErr[0]    = '\0';
            menu->resume = false;
            return true;
        }
        snprintf(napErr, sizeof(napErr), "%s", menu->err != NULL && menu->err[0] != '\0' ? menu->err : "Cannot boot it");
        debugf("NabuMenu: menu.nap's %s: %s\r\n", nap, napErr);
        menu->fastLen = menu->romLen = menu->msxLen = menu->conLen = 0;
        menu->disk    = 0;
    }
    else
        napErr[0] = '\0';
    menuJoin(nap, menu->startDir, NMENU_NAP_FILE);
    if (!ESP_fileSize(nap, &size, &isDir) || isDir)
    {
        menu->err = "";                                 // None: the menu as it is.
        return false;
    }
    menu->choice = NMENU_BOOT_FILE;
    strcpy(menu->choicePath, nap);
    if (!menuCheckFile())
    {
        menu->napOff = true;                            // Not a program this firmware runs: this menu.
        return false;
    }
    menu->napRunning = true;
    menu->resume     = false;
    return true;
}

// Network files, or what it asked for (napPath, "hcca/..."). The card may not be there.
static bool menuNetJob(void)
{
    NabuNative_Scan(menu->startDir);
    menu->choice = NMENU_BOOT_FILE;
    napErr[0]    = '\0';
    if (napPath[0] != '\0')
    {
        snprintf(menu->choicePath, sizeof(menu->choicePath), "%s", napPath);
        napPath[0] = '\0';
        menu->netResume = true;                         // Back to it when this ends.
        if (menuCheckFile())
            return true;
        snprintf(napErr, sizeof(napErr), "%s", menu->err != NULL && menu->err[0] != '\0' ? menu->err : "Cannot boot it");
        debugf("NabuMenu: %s: %s\r\n", menu->choicePath, napErr);
        menu->fastLen = menu->romLen = menu->msxLen = menu->conLen = 0;
        menu->disk    = 0;
        NabuNative_SetFile(NULL, 0);
    }
    menu->netResume = false;
    strcpy(menu->choicePath, NNET_PROGRAM);
    menu->netRunning = menuCheckFile();
    return menu->netRunning;
}

static bool menuNetWanted(void)
{
    return menu->netResume || strncmp(napPath, NNET_DIR "/", strlen(NNET_DIR) + 1) == 0;
}

static void menuJob(void *ctx)
{
    (void)ctx;
    bool ok = true;

    NabuDisk_Flush(menuCpu);                            // What a floppy had written, before anything else.
    if (menu->cfgDirty)                                 // The MSX2's menu changed its speeds meanwhile.
    {
        menu->cfgDirty = false;
        menuWriteCfg();
    }

    switch (menu->op)
    {
        case NMENU_CMD_OPEN:
            ok = menuOpen();
            break;

        case NMENU_CMD_ENTER:
        case NMENU_CMD_UP:
            ok = menuList(menu->newDir);
            if (ok)
            {
                // The cursor goes on the folder that it comes out of.
                jobBuf[0] = '\0';
                if (strlen(menu->newDir) < strlen(menu->dir))
                {
                    const char *slash = strrchr(menu->dir, '/');
                    strcpy(jobBuf, slash != NULL ? slash + 1 : menu->dir);
                }
                strcpy(menu->dir, menu->newDir);
                menu->top = 0;
                menuSeek(jobBuf);
            }
            else
            {
                menu->err = "Cannot read folder";
                menuList(menu->dir);
            }
            break;

        case NMENU_CMD_HCCA:
        case NMENU_CMD_ROM:
        case NMENU_CMD_PHYS:
            menuSaveChoice();
            break;

        case NMENU_CMD_FILE:
            if (menu->listKept)                         // Still there? The list is from the card's .menu/.
            {
                uint32_t size;
                bool     isDir;
                if (!ESP_fileSize(menu->choicePath, &size, &isDir))
                {
                    menuIndexDrop(menu->dir);
                    menu->err = "Not there now. Open the folder again";
                    ok = false;
                    break;
                }
            }
            // Falls through.
        case NMENU_CMD_LAST:
            if (menu->choice == NMENU_BOOT_FILE)
                ok = menuCheckFile();
            if (ok)
                menuSaveChoice();
            break;

        case NMENU_CMD_STAR:
        case NMENU_CMD_MMKEY:
            ok = menuFavWrite();
            break;

        case NMENU_CMD_SET:
            menuWriteCfg();
            break;

        case NMENU_CMD_UNZIP:
            ok = menuUnzip();
            break;

        case NMENU_CMD_NAP:
            menu->napRetry = false;
            ok = menuNetWanted() && !menu->saverAuto ? menuNetJob() : menuNapJob();
            break;

        case NMENU_CMD_NET:
            napPath[0] = '\0';
            ok = menuNetJob();
            break;

        case NMENU_CMD_SAVER:
            if (menu->saverOp == 3)
            {
                ok = menuSaverBoot();
                break;
            }
            if (menu->saverOp == 2)
                menuSaverStep(menu->saverDir);
            menuWriteCfg();
            break;
    }
    menu->jobOk = ok;
}

static void menuStartJob(uint8_t op)
{
    t_CoreMsg msg;
    memset(&msg, 0, sizeof(msg));
    msg.type      = MSG_CORE0_JOB;
    msg.context   = menu;
    msg.jobOp.fn  = menuJob;
    msg.jobOp.ctx = menu;

    menu->op      = op;
    menu->jobOk   = false;
    menu->failed  = false;
    menu->fastLen = 0;
    menu->romLen  = 0;
    menu->msxLen  = 0;
    menu->conLen  = 0;
    menu->disk    = 0;
    menu->busy    = true;
    menu->stopList = menu->listing = false;
    if (!queue_try_add(&menuCpu->requestQueue, &msg))
    {
        menu->busy   = false;
        menu->failed = true;
        menu->err    = "Request queue full";
    }
}

static void menuFail(const char *err);

// NMENU_CMD_NAP: its job, or this menu (menu.nap off, or "*builtin" asked for).
static void menuNapStart(void)
{
    if (menu->napT0 == 0)
        menu->napT0 = (uint32_t)(time_us_64() / 1000) | 1;
    menu->streamLen = menu->streamPos = 0;
    menu->autoWait = menu->autoGo = false;
    if (menu->napStop)
        menu->saverTimed = menu->saverAuto = menu->autoDue = false;
    if ((menu->napOff || menu->napSkip) && !menuNetWanted() && !menu->saverAuto && !menu->autoDue)
    {
        menu->napSkip = false;
        menuFail("");
        return;
    }
    menu->choice = NMENU_BOOT_FILE;                     // (resume as it was: the menu's own, if no menu.nap)
    menuStartJob(NMENU_CMD_NAP);
}

// Collect our job's response from the shared queue.
static void menuCheckJob(void)
{
    t_CoreMsg msg;

    if (!NabuMSX_On())
        NabuMsx2Disk_Drop(menuCpu);                     // Of before a reset.
    if (!queue_try_peek(&menuCpu->responseQueue, &msg))
        return;
    if (msg.type != MSG_JOB_COMPLETE || msg.context != menu)
        return;
    queue_try_remove(&menuCpu->responseQueue, &msg);
    if (menu->busy)
    {
        __dmb();
        menu->failed = !menu->jobOk;
        menu->busy   = false;
        if (menu->failed && menu->err != NULL)
            debugf("NabuMenu: %s\r\n", menu->err);
        if (menu->choice == NMENU_BOOT_FILE && menu->fastLen > 0)
            menu->stream[menu->streamLen++] = 1;        // After FILE and LAST, the stream was empty.
        else if (menu->op == NMENU_CMD_NAP && menu->failed && menu->napRetry &&
                 (uint32_t)(time_us_64() / 1000) - menu->napT0 < 5000)
            menu->stream[menu->streamLen++] = 3;        // Ask again.
        if (menu->napWanted)                            // NMENU_CMD_NAP came while it ran: now.
        {
            menu->napWanted = false;
            menuNapStart();
        }
    }
}

// ---------------------------------------------------------------------------
// Commands (Core 1)
// ---------------------------------------------------------------------------
// Append a zero terminated string of at most max characters, a '~' standing for what does not fit: the
// start of a path, the middle of a name (its end often tells files apart).
static void menuPut(const char *s, int max, bool path)
{
    int      len  = (int)strlen(s);
    int      head = len, tail = 0;
    uint8_t *out  = &menu->stream[menu->streamLen];

    if (len > max)
    {
        head = path ? 0 : (max - 1) * 2 / 3;
        tail = max - 1 - head;
    }
    memcpy(out, s, head);
    out += head;
    if (len > max)
    {
        *out++ = '~';
        memcpy(out, &s[len - tail], tail);
        out += tail;
    }
    *out++ = 0;
    menu->streamLen = (uint8_t)(out - menu->stream);
}

// Of the screen: 80 only where it can be shown.
static int menuCols(void)
{
    return menu->cols == 80 && menu->wide == 1 ? 80 : 40;
}

// Its icon in the menu (mkmenu.py): what it would boot as, as far as its name says.
static uint8_t menuIconOf(const char *path)
{
    enum { I_FOLDER = 1, I_UP, I_NABU, I_CV, I_SG, I_SMS, I_GG, I_MSX, I_MSX2, I_NES, I_PCE, I_VEC, I_ZIP, I_AGI, I_SCI,
           I_ROM, I_DISK, I_BAS, I_SNES = 27, I_VIDEO, I_WEB, I_GAME, I_C64 };
    if (NabuNative_IsApp(path))                         // A .nap itself (what a plugin opens: below).
        return 26;
    if (menuIsDisk(path) || NabuDisk_IsImage(path))
        return I_DISK;
    if (menuIsBas(path))
        return I_BAS;
    switch (menuConsoleOwn(path) != NCON_NONE ? menuConsoleOwn(path) : menuConsole(path))    // A plugin's: as its kind.
    {
        case NCON_COLECO: return I_CV;
        case NCON_SG1000: return I_SG;
        case NCON_SMS:    return I_SMS;
        case NCON_GG:     return I_GG;
        case NCON_MSX2:   return I_MSX2;
        case NCON_NES:    return I_NES;
        case NCON_PCE:    return I_PCE;
        case NCON_VEC:    return I_VEC;
        case NCON_GAL:    return I_ZIP;
        case NCON_AGI:    return I_AGI;
        case NCON_SCI:    return I_SCI;
        case NCON_AWE:    return I_GAME;
        case NCON_DOOM:   return I_GAME;
        case NCON_WEB:    return I_WEB;
        case NCON_VIDEO:  return I_VIDEO;
        case NCON_TI:     return I_GAME;
        case NCON_C64:    return NabuNative_PluginFor(path) != NULL ? I_GAME : I_C64;  // (a .prg in a folder vic20)
        case NCON_NATIVE: return I_GAME;
        case NCON_GB:     return 25;
        case NCON_A26:    return I_GAME;
        case NCON_TEXT:   return 23;
        case NCON_XT:     return I_DISK;
        case NCON_SNES:   return I_SNES;
        default:          break;
    }
    if (menuIsRom(path))                                // An MSX cartridge, or a NABU IPL if its size says so.
        return menuIsBin(path) && menuFolder(path) < 0 ? I_ROM : I_MSX;
    return I_NABU;                                      // .nabu, .pak
}

static uint8_t menuIcon(uint32_t i)
{
    static char path[NMENU_PATH_LEN + NMENU_NAME_LEN] MENU_BUF;

    if (menuType(i) == NMENU_ENT_DIR)
        return 1;
    if (menuType(i) == NMENU_ENT_PARENT)
        return 2;
    snprintf(path, sizeof(path), "%s/%s", menu->dir, menuName(i));
    return menuIconOf(path);
}

#include "NabuMenuFav.inl"

static void menuFail(const char *err)
{
    menu->failed = true;
    menu->err    = err;
}


// The segment as the IPL leaves it, and its marks at the top of RAM. The menu's code in RAM below it then
// jumps to it. No adapter was needed, so the program gets the real one unless it is one of a set.
static void menuFastBoot(t_Z80CPU *cpu)
{
    uint8_t *ram = &cpu->_z80PSRAM->RAM[NABU_RAM_BANK * MEMORY_PAGE_SIZE];

    ram[0xFFEE] = 0x02;                                 // Control register less the ROM bit.
    ram[0xFFF8] = 0x05;
    memcpy(&ram[NABU_LOAD_ADDR], &cpu->_z80PSRAM->RAM[NABU_HCCA_BANK * MEMORY_PAGE_SIZE], menu->fastLen);
    ram[0xFFFE] = 0xA5;
    ram[0xFFFF] = 0x5A;

    if (menuIsSegment(menu->choicePath))
        NabuHCCA_Attach(cpu, menu->choicePath);
    else
        NabuHCCA_Detach(cpu);
}

// A RomWBW card (Les Bird's, the picoZ80 in its socket): the scratch register of its 16C550 at 48h keeps what is
// written. Without it the port reads FFh (or, were 40h-4Fh the PSG's on some board, a write there only sets its
// address latch, which every PSG write sets again).
static bool menuRomWBWCard(t_Z80CPU *cpu)
{
    uint8_t old = Z80CPU_readPhysicalIO(cpu, 0x4F), a, b;

    Z80CPU_writePhysicalIO(cpu, 0x4F, 0x5A);
    a = Z80CPU_readPhysicalIO(cpu, 0x4F);
    Z80CPU_writePhysicalIO(cpu, 0x4F, 0xA5);
    b = Z80CPU_readPhysicalIO(cpu, 0x4F);
    Z80CPU_writePhysicalIO(cpu, 0x4F, old);
    return a == 0x5A && b == 0xA5;
}

// NabuPC_ReadRom, but not in a RomWBW card's socket: what is there is the card's ROM, it stays as at the start.
static bool menuReadRom(t_Z80CPU *cpu, char *name, size_t len)
{
    name[0] = '\0';
    if (menu->romwbw < 0)
        menu->romwbw = menuRomWBWCard(cpu) ? 1 : 0;
    return menu->romwbw == 1 || !NabuPC_OwnsRom() || NabuPC_ReadRom(cpu, name, len);
}

static void menuHwLine(const char *text)
{
    int w = menuCols() - 3, n = (int)strlen(text);            // streamz: its 0 within the columns.

    if (n > w)
        n = w;
    debugf("NabuMenu: hardware '%.*s'\r\n", n, text);
    if (menu->streamLen + n + 1 > (int)sizeof(menu->stream))
        return;
    memcpy(&menu->stream[menu->streamLen], text, n);
    menu->streamLen += n;
    menu->stream[menu->streamLen++] = 0;
}

static uint8_t menuPhysFound(t_Z80CPU *cpu)
{
    const uint8_t *ids = NabuDisk_Slots(cpu);
    uint8_t        found = 0;

    for (int s = 0; s < 4; s++)
        found |= ids[s] == NDISK_FDC_ID ? 1 : ids[s] == NDISK_HDD_ID ? 2 : 0;
    if (menu->romwbw < 0)
        menu->romwbw = menuRomWBWCard(cpu) ? 1 : 0;
    return (uint8_t)(found | (menu->romwbw == 1 ? 4 : 0));
}

// The firmware's version: the model's version.txt, as the build has it.
#define NMENU_STR2(x) #x
#define NMENU_STR(x)  NMENU_STR2(x)
#ifdef PROJECT_VER
#define NMENU_VERSION NMENU_STR(PROJECT_VER)
#else
#define NMENU_VERSION "?"
#endif

// The main menu's title, with the version, and its list: the VDP, the option slots' cards (their IDs at xF),
// the RomWBW card.
static void menuHardware(t_Z80CPU *cpu)
{
    static const char *const vdps[] = {"TMS9918A", "F18A", "PICO9918", "PICO9918 PRO"};
    char           line[96];
    int            n;
    const uint8_t *ids = NabuDisk_Slots(cpu);

    menu->streamLen = menu->streamPos = 0;
    menuHwLine("NABU-RP v" NMENU_VERSION);
#ifdef NABU_HOST
    menuHwLine("");                                 // the bootloader, the CPU: real hardware only
    menuHwLine("");
#else
    {
        // The bootloader: its entry in the flash partition table.
        const t_FlashPartitionHeader *part = (const t_FlashPartitionHeader *)FLASH_START_PARTITION_TABLE_ADDR;
        const char *ver = part->config[FLASH_APP_BOOTLOADER].version;
        line[0] = 0;
        if (part->configured == FLASH_APP_CONFIGURED_FLAG && ver[0] > ' ' && (uint8_t)ver[0] < 0x7F)
            snprintf(line, sizeof(line), "Bootloader v%.*s", (int)strnlen(ver, FLASHHDR_VERSION_SIZE), ver);
        menuHwLine(line);

        // The chip: QFN60 = RP2350A, QFN80 = RP2350B; its revision as the SDK's rp2350_chip_version() has it (2 = A2);
        // its clock as it runs.
        uint32_t id  = *(volatile uint32_t *)(SYSINFO_BASE + SYSINFO_CHIP_ID_OFFSET);
        uint32_t rev = (id & SYSINFO_CHIP_ID_REVISION_BITS) >> SYSINFO_CHIP_ID_REVISION_LSB;
        bool     a   = (*(volatile uint32_t *)(SYSINFO_BASE + SYSINFO_PACKAGE_SEL_OFFSET) & 1) != 0;
        snprintf(line, sizeof(line), "CPU RP2350%c A%lu %luMHz", a ? 'A' : 'B', (unsigned long)((rev & 3u) | ((rev & 8u) >> 1)),
                 (unsigned long)((clock_get_hz(clk_sys) + 500000) / 1000000));
        menuHwLine(line);
    }
#endif
    if (menu->wide < 0)
    {
        menu->vdp  = NabuF18A_Identify(cpu, menu->vdpVer);
        menu->wide = menu->vdp != NF18_NONE ? 1 : 0;
    }
    if (menu->romwbw < 0)
        menu->romwbw = menuRomWBWCard(cpu) ? 1 : 0;
    n = snprintf(line, sizeof(line), "Video %s", vdps[menu->vdp & 3]);
    if (menu->vdp == NF18_F18A)
        n += snprintf(line + n, sizeof(line) - n, " v%u.%u", menu->vdpVer[0] >> 4, menu->vdpVer[0] & 15);
    else if (menu->vdp != NF18_NONE)
        n += snprintf(line + n, sizeof(line) - n, " v%u.%u.%u", menu->vdpVer[1] >> 4, menu->vdpVer[1] & 15, menu->vdpVer[2]);
    char rom[8];
    if (!menuReadRom(cpu, rom, sizeof(rom)))
        snprintf(line + n, sizeof(line) - n, "   ROM none");
    else if (rom[0] != '\0')
        snprintf(line + n, sizeof(line) - n, "   ROM %s", rom);
    menuHwLine(line);
    n = snprintf(line, sizeof(line), "Slots");
    for (int s = 0; s < 4; s++)
    {
        const char *name = ids[s] == NDISK_FDC_ID ? "FDC" : ids[s] == NDISK_HDD_ID ? "HDD" : ids[s] == 0x08 ? "RS232" : NULL;
        if (ids[s] == 0xFF || ids[s] == 0x00)           // Empty: FF, or 00 on some boards (an option adaptor
            continue;                                   // across the slots).
        if (name != NULL)
            n += snprintf(line + n, sizeof(line) - n, " %s", name);
        else
            n += snprintf(line + n, sizeof(line) - n, " ?%02X", ids[s]);
    }
    if (menu->romwbw == 1)
        n += snprintf(line + n, sizeof(line) - n, " RomWBW");
    if (n == 5)
        snprintf(line + n, sizeof(line) - n, " none");
    menuHwLine(line);
}

// The boot ROM of our own, for a device: 0 the network adapter, 1 the floppy, 2 the hard disk.
static void menuBootRom(t_Z80CPU *cpu, uint8_t device)
{
    uint8_t *rom = &cpu->_z80PSRAM->RAM[NABU_MENU_IPL_BANK * MEMORY_PAGE_SIZE];

    memset(rom, 0, NABU_BOOT_ROM_SIZE);
    memcpy(rom, nabuBootRom, sizeof(nabuBootRom));
    rom[NABU_BOOT_ROM_DEVICE] = device;
    NabuPC_SetRom(cpu, NABU_MENU_IPL_BANK, NABU_BOOT_ROM_SIZE);
}

volatile bool   NabuMenu_HoldLook;
static uint32_t menuHoldT0;
static bool     menuKeyOn;                              // menuKeyIO is there.

bool NabuMenu_Held(uint8_t b)
{
    if ((b | 0x10) != 0xFA && (uint32_t)(time_us_64() / 1000) - menuHoldT0 < NMENU_HOLD_MS)
        return false;
    NabuMenu_HoldLook = false;
    if (b != 0xFA || (uint32_t)(time_us_64() / 1000) - menuHoldT0 >= NMENU_HOLD_MS)
        return false;
    debugf("NabuMenu: TV/NABU was held\r\n");
    if (NabuConsole_On() != NCON_NATIVE)                // (that one ends itself: conExitAsk)
        NabuMenu_Return(menuCpu);
    return true;
}

// The keyboard's data port of a Z80 program.
static uint8_t menuKeyIO(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (!read)
    {
        Z80CPU_writePhysicalIO(cpu, addr, data);
        return data;
    }
    data = Z80CPU_readPhysicalIO(cpu, addr);
#ifdef NABU_HOST
    if (menu->active)                                   // For the tests: what came before the board ran is lost.
        return (data | 0x10) == 0xFA ? 0x94 : data;
#endif
    if (NabuMenu_HoldLook)
        (void)NabuMenu_Held(data);
    return data;
}

static void menuKeyPort(t_Z80CPU *cpu, bool on)
{
    menuKeyOn = on;
    for (int idx = NABU_IO_KBD_DATA; idx < IO_PAGE_SIZE; idx += 256)
    {
        if (on && cpu->_z80PSRAM->ioPtr[idx] == NULL)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc)menuKeyIO;
        else if (!on && cpu->_z80PSRAM->ioPtr[idx] == (t_MemoryFunc)menuKeyIO)
            cpu->_z80PSRAM->ioPtr[idx] = NULL;
    }
    __dsb();
    xip_cache_clean_all();                              // As in NabuPC_Init.
}

// A ROM of NABU's starts cold: A5 5A at FFFEh is a warm start to it, and Ver 14, 14p and 17 then do not look for the
// adapter and the disks but go by what they left at FFECh. The fast boot and our boot ROM leave the one without the other.
static void menuColdStart(t_Z80CPU *cpu)
{
    uint8_t *ram = &cpu->_z80PSRAM->RAM[NABU_RAM_BANK * MEMORY_PAGE_SIZE];

    ram[0xFFFE] = ram[0xFFFF] = 0;
}

static void menuCommand(t_Z80CPU *cpu, uint8_t cmd)
{
    uint16_t idx = menu->arg[0] | (menu->arg[1] << 8);
    char     text[NMENU_PATH_LEN + 2];

    NabuF18A_Restore(cpu);                              // After a reset. Not then, it needs the bus.
    if (cmd == NMENU_CMD_PHYS && (idx > 2 || (menu->phys & (1 << idx)) == 0))
    {
        menu->choice    = NMENU_BOOT_NONE;
        menu->streamLen = menu->streamPos = 0;
        menu->err       = "Not found";
        menu->stream[menu->streamLen++] = 2;
        return;
    }
    if (cmd == NMENU_CMD_ROM && !menuReadRom(cpu, text, 8))
    {
        menu->choice    = NMENU_BOOT_NONE;
        menu->streamLen = menu->streamPos = 0;
        menu->err       = "Cannot read the NABU's ROM";
        menu->stream[menu->streamLen++] = 2;
        return;
    }
    // The real adapter must be reachable whatever the SD card is doing; the choice is just not saved.
    if ((cmd == NMENU_CMD_HCCA || cmd == NMENU_CMD_ROM || cmd == NMENU_CMD_PHYS) && menu->busy)
    {
        menu->choice    = cmd == NMENU_CMD_HCCA ? NMENU_BOOT_HCCA : cmd == NMENU_CMD_PHYS ? NMENU_BOOT_FLOPPY + idx :
                          NMENU_BOOT_ROM;
        menu->streamLen = menu->streamPos = 0;
        return;
    }
    // Whatever a job is doing: the menu asks before it reads the card.
    if (cmd == NMENU_CMD_CFG)
    {
        if (menu->startMs == 0)
            menu->startMs = (uint32_t)(time_us_64() / 1000) | 1;
        if (menu->wide < 0)
        {
            menu->vdp  = NabuF18A_Identify(cpu, menu->vdpVer);
            menu->wide = menu->vdp != NF18_NONE ? 1 : 0;
        }
        menu->phys      = menuPhysFound(cpu);
        menu->streamLen = menu->streamPos = 0;
        menu->stream[menu->streamLen++] = (uint8_t)menuCols();
        menu->stream[menu->streamLen++] = (uint8_t)menu->wide;
        menu->stream[menu->streamLen++] = menu->phys;
        return;
    }
    if (cmd == NMENU_CMD_ITEMS)
    {
        menuItemsMake((uint8_t)idx, (idx >> 8) != 0);
        menu->streamLen = menu->streamPos = 0;
        menu->stream[menu->streamLen++] = itemSel;
        menu->stream[menu->streamLen++] = itemCount;
        menu->stream[menu->streamLen++] = items[itemSel] & 15;
        return;
    }
    if (cmd == NMENU_CMD_ITEM)
    {
        menuItemRow((uint8_t)idx);
        return;
    }
    if (cmd == NMENU_CMD_MMROW)
    {
        menuMmRow((uint8_t)idx);
        return;
    }
    if (cmd == NMENU_CMD_HW)
    {
        menuHardware(cpu);
        return;
    }
    if (cmd == NMENU_CMD_FONT)
    {
        memcpy(menu->stream, &nabuMenuGlyphs[(idx & 15) * 128], 128);
        menu->streamLen = 128;
        menu->streamPos = 0;
        return;
    }
    if (cmd == NMENU_CMD_SET && (idx >> 8) == 5)
    {
        menuSetText(idx & 0xFF);
        return;
    }
    if (cmd == NMENU_CMD_SET)
    {
        if ((idx >> 8) == 1)
            menu->timeout = (idx & 0xFF) > 99 ? 99 : (uint8_t)(idx & 0xFF);
        else if ((idx >> 8) == 2)
            menu->moon = !menu->moon;
        else if ((idx >> 8) == 3 || (idx >> 8) == 4)
            menuSetStep((idx >> 8) == 4, (idx & 0xFF) == 1);
        else
            menu->cols = (idx & 0xFF) == 80 ? 80 : 40;
        menu->streamLen = menu->streamPos = 0;
        if (!menu->busy)
            menuStartJob(cmd);                          // Else it is saved with the next choice.
        return;
    }
    if (cmd == NMENU_CMD_SAVER && (idx >> 8) < 2)
    {
        menu->streamLen = menu->streamPos = 0;
        if ((idx >> 8) == 1)
        {
            menu->saverMin = (idx & 0xFF) > 99 ? 99 : (uint8_t)(idx & 0xFF);
            menu->saverOp  = 1;
            if (!menu->busy)
                menuStartJob(cmd);                      // Else it is saved with the next choice.
            return;
        }
        uint16_t secs = menu->saver[0] == '\0' ? 0 : menu->saverMin == 0 ? 30 : (uint16_t)(menu->saverMin * 60);
        menu->stream[menu->streamLen++] = (uint8_t)secs;
        menu->stream[menu->streamLen++] = (uint8_t)(secs >> 8);
        menu->stream[menu->streamLen++] = (uint8_t)(menu->saverMin | (menu->saverAuto ? 0x80 : 0));
        menu->saverAuto = false;                        // (80h: the one before ended by time, the next now)
        menuPut(strcmp(menu->saver, NMENU_SAVER_RANDOM) == 0 ? "Random" : strcmp(menu->saver, NMENU_SAVER_ALL) == 0 ? "All, 30 s each" :
                menu->saver[0] != '\0' ? menu->saver : "off", menuCols() == 80 ? 58 : 33, false);  // (40: on a row of its own)
        return;
    }
    if (cmd == NMENU_CMD_GO)
    {
        if (menu->choice == NMENU_BOOT_NONE)
            return;                                     // The menu starts over.
        menu->active = false;
        if (menu->autoGo)                               // (before a console or an MSX, which keep the ports as they are)
        {
            menu->autoGo = false;
            menuKeyPort(cpu, true);
            menuHoldT0        = (uint32_t)(time_us_64() / 1000);
            NabuMenu_HoldLook = true;
        }
        bool file = menu->choice == NMENU_BOOT_FILE;    // The MSX and the consoles have their own timing.
        NabuPC_RealSpeed(!menu->nabuMax && !(file && (menu->turbo || menu->msxLen > 0 || menu->conLen > 0)));
        NabuMenu_SaverOn = menu->choice == NMENU_BOOT_FILE && menuIsSaver(menu->choicePath);
        if (menu->vdp != NF18_NONE)                     // A Z80 program's colours too: it can be ended before it puts
            f18Restore = true;                          // them back (All's time, RESET).
        if (menu->saverTimed)                           // All: this one's time from now.
        {
            menu->saverTimed = false;
            uint32_t until   = (uint32_t)(time_us_64() / 1000) + NMENU_SAVER_ALL_MS;
            menu->saverUntil = until != 0 ? until : 1;
        }
        if (menu->choice == NMENU_BOOT_FILE && menu->fastLen > 0)
            menuFastBoot(cpu);
        else if (menu->choice == NMENU_BOOT_FILE && menu->romLen == 0 && menu->msxLen == 0 && menu->conLen == 0 && menu->disk == 0)
            NabuHCCA_Attach(cpu, menu->choicePath);
        else
            NabuHCCA_Detach(cpu);
        if (menu->choice == NMENU_BOOT_FILE && menu->romLen > 0)
        {
            // Its own bank: the IPL must still be there after a reset.
            memcpy(&cpu->_z80PSRAM->RAM[NABU_MENU_IPL_BANK * MEMORY_PAGE_SIZE],
                   NMSX_CART(cpu), menu->romLen);
            NabuPC_SetRom(cpu, NABU_MENU_IPL_BANK, (uint16_t)menu->romLen);
            menuColdStart(cpu);
            int real = menuWantsRealRam(menu->choicePath);
            if (real != 0)
                (void)NabuPC_RealRam(cpu, NMENU_TRAMP, real == 2);
        }
        else if (menu->choice == NMENU_BOOT_FILE && menu->disk != 0)
        {
            menuBootRom(cpu, menu->disk == 2 ? 2 : 1);      // Our cards.
            NabuDisk_Start(cpu);
        }
        else if (menu->choice == NMENU_BOOT_FLOPPY || menu->choice == NMENU_BOOT_HARD)
            menuBootRom(cpu, menu->choice == NMENU_BOOT_HARD ? 2 : 1);  // The physical ones.
        else if (menu->choice == NMENU_BOOT_ROMWBW)
            NabuPC_BootPhysical(cpu, NMENU_TRAMP);          // The card's memory, its ROM flat; the JP 0 after GO.
        else if (menu->choice == NMENU_BOOT_HCCA ||
                 (menu->choice == NMENU_BOOT_FILE && menu->fastLen == 0 && menu->msxLen == 0 && menu->conLen == 0))
            menuBootRom(cpu, 0);                        // The real adapter, or the one inside (a .pak).
        else
        {
            if (menu->choice != NMENU_BOOT_FILE)        // Autoboot, the last choice: not read yet.
                (void)menuReadRom(cpu, text, 8);
            NabuPC_SetRom(cpu, NABU_ROM_BANK, 0);       // The motherboard's: NABU's ROM.
            if (menu->choice != NMENU_BOOT_FILE)        // (a program has it under it too)
                menuColdStart(cpu);
        }
        if (menu->choice == NMENU_BOOT_FILE && menu->msxLen > 0)
            NabuMSX_Start(cpu, menu->msxLen, menu->ownBios, false);
        else if (menu->choice == NMENU_BOOT_FILE && menu->conLen > 0 && (strcmp(menu->gamePath, menu->choicePath) != 0 ? menuConsoleOwn(menu->gamePath) : menuConsole(menu->gamePath)) == NCON_MSX2)
        {
            NabuConsole_Load(NCON_MSX2);
            NabuMSX_Start(cpu, menu->conLen, menu->ownBios, true);
        }
        else if (menu->choice == NMENU_BOOT_FILE && menu->conLen > 0)
        {
            // Out of a zip: the firmware's own driver (menuCheckFile's choice; a plugin reads its own file, not
            // the game unpacked here).
            bool          zipped = strcmp(menu->gamePath, menu->choicePath) != 0;
            t_NabuConsole type = menu->plugin ? NCON_NATIVE : zipped ? menuConsoleOwn(menu->gamePath) : menuConsole(menu->gamePath);
            NabuConsole_Start(cpu, type, menu->conLen);
        }
        debugf("NabuMenu: booting %s\r\n", menu->choice == NMENU_BOOT_FILE ? menu->choicePath :
               menuIsPhys(menu->choice) ? menuPhysTitle[menu->choice - NMENU_BOOT_FLOPPY] :
               menu->choice >= NMENU_BOOT_ROM ? NMENU_ROM_TITLE : "Network");
        return;
    }
    if (cmd == NMENU_CMD_PROG)                          // While it is busy too.
    {
        menu->streamLen = menu->streamPos = 0;
        if (menu->busy && menu->listing && !menu->stopList)
        {
            snprintf(text, sizeof(text), "Reading... %lu files (Esc: stop)", (unsigned long)menu->listRead);
            menuPut(text, menuCols() - 2, false);
        }
        return;
    }
    if (cmd == NMENU_CMD_STOP)
    {
        menu->stopList = true;
        return;
    }
    if (menu->busy)
    {
        if (cmd == NMENU_CMD_NAP)                       // After the job (one from before the reset).
        {
            menu->napWanted = true;
            menu->napStop   = idx != 0;
        }
        return;
    }

    menu->streamLen = menu->streamPos = 0;
    if (cmd == NMENU_CMD_HCCA || cmd == NMENU_CMD_ROM || cmd == NMENU_CMD_PHYS || cmd == NMENU_CMD_LAST)
        menu->resume = false;                           // Booted from the main menu.
    switch (cmd)
    {
        case NMENU_CMD_OPEN:
            menuStartJob(cmd);
            break;

        case NMENU_CMD_PAGE:
        {
            // The browser's row 0: " NABU-RP " (painted by the menu), the folder (its end if long), the page
            // ("n/m") at the right ("" if the folder is empty).
            char page[16], line[96];
            int  cols = menuCols(), w = cols - 9 - 11;
            page[0] = '\0';
            if (menu->count > 0)
                snprintf(page, sizeof(page), "%d/%d%s", menu->sel / NMENU_ROWS + 1, (menu->count + NMENU_ROWS - 1) / NMENU_ROWS,
                         menu->listCut || menu->listLong > 0 ? "+" : "");  // Not all of the folder.
            snprintf(text, sizeof(text), "/%s", menu->dir);
            int len = (int)strlen(text);
            snprintf(line, sizeof(line), " NABU-RP %s%-*.*s%10s ", len > w ? "~" : "", len > w ? w - 1 : w, len > w ? w - 1 : w,
                     len > w ? text + len - (w - 1) : text, page);
            menuPut(line, cols, false);
            break;
        }

        case NMENU_CMD_RESUME:
            menu->stream[menu->streamLen++] = menu->resume;
            menu->resume = false;
            break;

        case NMENU_CMD_ENTER:
        case NMENU_CMD_UP:
            if (cmd == NMENU_CMD_UP ||
                (idx < menu->count && menuType(idx) == NMENU_ENT_PARENT))
            {
                if (menu->dir[0] == '\0')
                {
                    menuFail("Top folder");
                    break;
                }
                strcpy(menu->newDir, menu->dir);
                char *slash = strrchr(menu->newDir, '/');
                *(slash != NULL ? slash : menu->newDir) = '\0';
            }
            else
            {
                if (idx >= menu->count || menuType(idx) != NMENU_ENT_DIR)
                {
                    menuFail("Not a folder");
                    break;
                }
                menuJoin(menu->newDir, menu->dir, menuName(idx));
            }
            menuStartJob(cmd);
            break;

        case NMENU_CMD_STAR:
            if (menuFavStar(idx))
                menuStartJob(cmd);
            else
                menuFail(menu->err);
            break;

        case NMENU_CMD_MMKEY:
            menu->failed = false;
            if (menuMmKey((uint8_t)idx))
                menuStartJob(cmd);
            break;

        case NMENU_CMD_FAV:
        {
            if ((items[itemSel] & 15) != IT_FAV && (items[itemSel] & 15) != IT_FAVDIR)
            {
                menuFail("Not found");
                break;
            }
            const t_MenuFav *f = &favs[items[itemSel] >> 4];
            if (f->dir)
            {
                strcpy(menu->newDir, f->path);
                menuStartJob(NMENU_CMD_ENTER);
                break;
            }
            strcpy(menu->choicePath, f->path);
            menu->choice = NMENU_BOOT_FILE;
            menu->resume = false;
            menuStartJob(NMENU_CMD_LAST);
            break;
        }

        case NMENU_CMD_ENTRY:
            if (idx >= menu->count)
                break;
            menu->stream[menu->streamLen++] = menuType(idx);
            menu->stream[menu->streamLen++] = menuIcon(idx);
            snprintf(text, sizeof(text), "%s%s", menuName(idx),
                     menuType(idx) == NMENU_ENT_DIR ? "/" : "");
            menuPut(text, menuCols() - 5, false);
            break;

        case NMENU_CMD_POS:
            if (idx >= menu->count)
                break;
            menu->sel = idx;
            strcpy(menu->selName, menuName(idx));
            break;

        case NMENU_CMD_TOP:
            if (idx < menu->count)
                menu->top = idx;
            break;

        case NMENU_CMD_UNZIP:
        {
            const char *dot = menu->sel < menu->count && (menuType(menu->sel) == NMENU_ENT_FILE || menuType(menu->sel) == NMENU_ENT_TOOBIG) ? strrchr(menuName(menu->sel), '.') : NULL;
            if (dot != NULL && strcasecmp(dot, ".zip") == 0)
            {
                menuJoin(menuUnzipPath, menu->dir, menuName(menu->sel));
                menuStartJob(cmd);
            }
            else
            {
                menu->failed = false;
                menuFind('u');
            }
            break;
        }

        case NMENU_CMD_FIND:
            menuFind((char)(idx & 0xFF));
            // Falls through.
        case NMENU_CMD_SEEK:
            menu->stream[menu->streamLen++] = (uint8_t)menu->sel;
            menu->stream[menu->streamLen++] = (uint8_t)(menu->sel >> 8);
            menu->stream[menu->streamLen++] = (uint8_t)menu->top;
            menu->stream[menu->streamLen++] = (uint8_t)(menu->top >> 8);
            break;

        case NMENU_CMD_INFO:
        {
            menu->stream[menu->streamLen++] = (uint8_t)menu->count;
            menu->stream[menu->streamLen++] = (uint8_t)(menu->count >> 8);
            menu->stream[menu->streamLen++] = menu->timeout;
            menu->stream[menu->streamLen++] = menu->lastType;
            menu->stream[menu->streamLen++] = menu->moon;
            const char *base = strrchr(menu->lastPath, '/');
            menuPut(menu->lastType == NMENU_BOOT_HCCA ? "Network" :
                    menuIsPhys(menu->lastType) ? menuPhysTitle[menu->lastType - NMENU_BOOT_FLOPPY] :
                    menu->lastType >= NMENU_BOOT_ROM ? NMENU_ROM_TITLE : base ? base + 1 : menu->lastPath, menuCols() - 10, false);
            snprintf(text, sizeof(text), "/%s", menu->dir);
            menuPut(text, menuCols() - 2, true);
            break;
        }

        case NMENU_CMD_HCCA:
            menu->choice = NMENU_BOOT_HCCA;
            menu->choicePath[0] = '\0';
            menuStartJob(cmd);
            break;

        case NMENU_CMD_ROM:
            menu->choice = NMENU_BOOT_ROM;
            menu->choicePath[0] = '\0';
            menuStartJob(cmd);
            break;

        case NMENU_CMD_PHYS:
            menu->choice = (uint8_t)(NMENU_BOOT_FLOPPY + idx);
            menu->choicePath[0] = '\0';
            menuStartJob(cmd);
            break;

        case NMENU_CMD_FILE:
            if (idx >= menu->count || menuType(idx) == NMENU_ENT_DIR ||
                menuType(idx) == NMENU_ENT_PARENT)
            {
                menuFail("Not a file");
                break;
            }
            menuJoin(menu->choicePath, menu->dir, menuName(idx));
            menu->choice = NMENU_BOOT_FILE;
            menu->resume = true;
            menuStartJob(cmd);
            break;

        case NMENU_CMD_LAST:
            if (menu->lastType == NMENU_BOOT_NONE)
            {
                menuFail("Nothing booted yet");
                break;
            }
            if (menuIsPhys(menu->lastType) && (menu->phys & (1 << (menu->lastType - NMENU_BOOT_FLOPPY))) == 0)
            {
                menuFail("Not found");
                break;
            }
            menu->choice = menu->lastType;
            strcpy(menu->choicePath, menu->lastType == NMENU_BOOT_FILE ? menu->lastPath : "");
            menuStartJob(cmd);
            break;

        case NMENU_CMD_SAVER:
            if ((idx >> 8) == 3)
            {
                static char folder[NMENU_PATH_LEN];
                if (menu->saver[0] == '\0')
                {
                    menuFail("No screensaver");
                    break;
                }
                menuJoin(folder, menu->startDir, NMENU_SAVER_DIR);
                if (strlen(folder) + 1 + strlen(menu->saver) >= sizeof(menu->choicePath))
                {
                    menuFail("Name too long");
                    break;
                }
                snprintf(menu->choicePath, sizeof(menu->choicePath), "%s/%s", folder, menu->saver);
                menu->choice = NMENU_BOOT_FILE;
                menu->resume = (idx & 0xFF) <= 2 ? (uint8_t)(idx & 0xFF) : 0;   // Started in the browser, the Settings.
                debugf("NabuMenu: screensaver %s\r\n", menu->choicePath);
            }
            menu->saverOp  = (uint8_t)(idx >> 8) == 3 ? 3 : 2;
            menu->saverDir = (idx & 0xFF) == 0xFF ? -1 : 1;
            menuStartJob(cmd);
            break;

        case NMENU_CMD_ERR:
            menuPut(menu->err != NULL ? menu->err : "SD card not answering", menuCols() - 2, false);
            break;

        case NMENU_CMD_NAP:
            menu->napStop = idx != 0;
            menuNapStart();
            break;

        case NMENU_CMD_NET:
            menu->choice = NMENU_BOOT_FILE;
            menu->resume = false;
            menuStartJob(cmd);
            break;
    }
}

// The instant autoboot is ready but TV/NABU still has time to stop it.
static bool menuAutoWaits(void)
{
    if (menu->autoWait && (uint32_t)(time_us_64() / 1000) - menu->startMs >= NMENU_INSTANT_MS)
        menu->autoWait = false;
    return menu->autoWait;
}

static uint8_t __func_in_RAM(NabuMenu_IO)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t result = data;

    if (!menu->active)
    {
        if (NabuNative_SdIO(cpu, read, (uint8_t)addr, data, &result))
            return result;
        if (read)
            return Z80CPU_readPhysicalIO(cpu, addr);
        Z80CPU_writePhysicalIO(cpu, addr, data);
        return data;
    }

    if ((addr & 0xFF) == NMENU_IO_CMD)
    {
        if (read)
        {
            NabuHCCA_PollCB(cpu);                       // A load left over from before a reset.
            menuCheckJob();
            result = menu->busy || menuAutoWaits() ? NMENU_ST_BUSY : menu->failed ? NMENU_ST_ERR : NMENU_ST_OK;
        }
        else
        {
            menuCommand(cpu, data);
        }
    }
    else if (read)
    {
        result = menu->streamPos < menu->streamLen ? menu->stream[menu->streamPos++] : 0;
    }
    else
    {
        menu->arg[0] = menu->arg[1];
        menu->arg[1] = data;
    }

    VIRTUAL_IO_WAIT(cpu);
    return result;
}

static uint8_t __func_in_RAM(NabuMenu_BackIO)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (read)
        return Z80CPU_readPhysicalIO(cpu, addr);
    if (data == 0xA5 && !menu->active)
        NabuMenu_Return(cpu);
    else
        Z80CPU_writePhysicalIO(cpu, addr, data);
    return data;
}

// ---------------------------------------------------------------------------
// Interface entry points
// ---------------------------------------------------------------------------
uint8_t NabuMenu_Reset(t_Z80CPU *cpu)
{
    if (menu == NULL)
        return 0;

    NabuMSX_Stop(cpu);
    NabuConsole_Stop(cpu);
    NabuHCCA_Detach(cpu);
    NabuDisk_Stop(cpu);
    NabuNative_SdReset();
    menu->active    = true;
    menu->autoGo    = false;
    if (menuKeyOn)
        menuKeyPort(cpu, false);
    NabuMenu_HoldLook = false;
#ifdef NABU_HOST
    if (getenv("KBD_LATE") != NULL)
        menuKeyPort(cpu, true);
#endif
    NabuPC_RealSpeed(false);
    menu->saverUntil = 0;                               // A key ended it, or its time did (saverAuto).
    NabuMenu_SaverOn = false;
    menu->choice    = NMENU_BOOT_NONE;
    menu->fastLen   = 0;
    menu->romLen    = 0;
    menu->msxLen    = 0;
    menu->conLen    = 0;
    menu->failed    = false;
    menu->napT0     = 0;
    menu->napWanted = false;
    menu->napStop   = false;
    menu->autoWait  = false;
    menu->startMs   = 0;
    menu->autoDue   = !menu->back;
    menu->back      = false;
    menu->streamLen = menu->streamPos = 0;
    NabuPC_SetRom(cpu, NABU_MENU_BANK, NABU_MENU_ROM_SIZE);
    return 0;
}

#ifdef NABU_HOST
void picoz80fw_menu_return(void);                   // mame/picoz80fw.c: an NMI, that resets at its 0066h.
#endif

void NabuMenu_Return(t_Z80CPU *cpu)
{
    if (menu == NULL)
        return;
    menu->back = true;
    // No /RESET pulse after what the firmware itself ran, and a screensaver: it clears the control register, and the video
    // relay clicks off and on. The menu ROM sets up every chip on the board. After other Z80 programs, and those
    // that used the option cards (only a /RESET stops those), there is one.
    bool soft = NabuMenu_SaverOn || (menu->choice == NMENU_BOOT_FILE && menu->disk == 0 && (menu->conLen > 0 || menu->msxLen > 0));
    if (NabuNative_UsedCards())
        soft = false;
    debugf("NabuMenu: back to the menu%s\r\n", soft ? "" : " (reset)");
    if (menu->napRunning)                               // menu.nap ended: by boot(), else by itself (TV/NABU, its
    {                                                   // return, an error): this menu until power off.
        menu->napRunning = false;
        if (napPath[0] == '\0' && !menu->napSkip)
        {
            menu->napOff = true;
            debugf("NabuMenu: menu.nap ended, the firmware's menu from now on\r\n");
        }
    }
#ifdef NABU_HOST
    (void)cpu;
    picoz80fw_menu_return();
#else
    Z80CPU_softReset = soft;
    cpu->forceReset  = true;                            // Core 1's loop resets: NabuMenu_Reset, the menu ROM at 0.
#endif
}

// For native programs (NabuNative.c).
const char *NabuMenu_StartDir(void)
{
    return menu != NULL ? menu->startDir : "";
}

void NabuMenu_Screen(uint8_t *cols, int8_t *wide, uint8_t *vdp)
{
    if (menu == NULL)
        return;
    *cols = menu->cols;
    *wide = menu->wide;
    *vdp  = menu->vdp;
}

bool NabuMenu_Boot(const char *path)
{
    if (menu == NULL || path == NULL)
        return false;
    while (*path == '/')
        path++;
    if (path[0] == '\0' || strlen(path) >= sizeof(napPath))
        return false;
    if (strcmp(path, "*builtin") == 0)
    {
        menu->napSkip = true;
        napPath[0]    = '\0';
    }
    else
        strcpy(napPath, path);
    debugf("NabuMenu: boot %s asked for\r\n", path);
    return true;
}

const char *NabuMenu_Opens(const char *path)
{
    if (menu == NULL || path == NULL)
        return NULL;
    while (*path == '/')
        path++;
    if (!menuIsImage(path))
        return NULL;
    const char *pl = menuPlugin(path);
    if (pl != NULL)
        return pl;
    if (menuIsBas(path))
        return "basic";
    t_NabuConsole c = menuConsoleOwn(path);
    if (c == NCON_NATIVE)
        return "nap";
    if (c != NCON_NONE && menuKind(c) != NULL)
        return menuKind(c);
    if (menuIsDisk(path) || NabuDisk_IsImage(path))
        return "disk";
    if (menuIsRom(path))
        return menuIsBin(path) && menuFolder(path) < 0 ? "ipl" : "msx";
    return "nabu";
}

// The plugin of what is in a zip (menuCheckFile's order): its path, or that of one to fetch. NULL: none, or not a zip.
static const char *menuZipPlugin(const char *path)
{
    uint32_t       size;
    int            files;
    const uint8_t *zip = NabuNet_Find(path, &size), *dir = zip != NULL ? zipDir(zip, size, &files) : NULL;
    const char    *slash = strrchr(path, '/');
    int            head = slash != NULL ? (int)(slash - path) + 1 : 0;
    bool           gaunt = false, games = false;
    static char    name[NMENU_PATH_LEN] MENU_BUF;

    if (dir == NULL)
        return NULL;
    if (NabuAgi_InZip(zip, size))
        return NabuNative_PluginForKind("agi", path);
    for (int i = 0; i < files && dir + 46 <= zip + size && zip32(dir) == 0x02014B50; i++)
    {
        int len = dir[28] | (dir[29] << 8), base = 0;
        if (dir + 46 + len > zip + size)
            break;
        for (int k = 0; k < len; k++)
        {
            if (dir[46 + k] == '/')
                base = k + 1;
        }
        gaunt |= len - base > 5 && memcmp(dir + 46 + base, "13603", 5) == 0;     // 136037-..., 136041-...: Gauntlet's.
        gaunt |= len - base > 5 && memcmp(dir + 46 + base, "13604", 5) == 0;
        if (len > base && head + len - base < (int)sizeof(name))
        {
            snprintf(name, sizeof(name), "%.*s%.*s", head, path, len - base, (const char *)dir + 46 + base);
            if (menuZipKind(name, zip32(dir + 24)))
            {
                games = true;
                const char *pl = menuIsNabu(name) ? NULL : menuPlugin(name);
                if (pl != NULL)
                    return pl;
            }
        }
        dir += 46 + len + (dir[30] | (dir[31] << 8)) + (dir[32] | (dir[33] << 8));
    }
    return games ? NULL : NabuNative_PluginForKind(gaunt ? "gauntlet" : "galaga", path);
}

const char *NabuMenu_NetInfo(const char *path, int what)
{
    if (menu == NULL || path == NULL)
        return NULL;
    t_NabuConsole c = menuConsoleOwn(path);
    switch (what)
    {
        case NAPP_NET_KIND:
            if (menuIsBas(path))
                return "basic";
            if (c == NCON_NATIVE)
                return "nap";
            if (c != NCON_NONE)
                return menuKind(c);
            return NabuDisk_IsImage(path) ? "disk" : menuIsRom(path) ? (menuIsBin(path) && menuFolder(path) < 0 ? "ipl" : "msx") : menuIsImage(path) ? "nabu" : NULL;

        case NAPP_NET_NEEDS:
            return c == NCON_GAL || menuPlugin(path) != NULL ? NULL : menuNapOnly(c);

        case NAPP_NET_WHY:                              // Every system has a TMS9918A's picture now.
            return NULL;

        case NAPP_NET_ZIP:
            return menuZipPlugin(path);
    }
    return NULL;
}

void NabuMenu_NapInfo(const char **bootErr, uint8_t *flags)
{
    *bootErr = "";
    *flags   = 0;
    if (menu == NULL)
        return;
    if (menu->netRunning)
    {
        menu->netRunning = false;
        *bootErr = napErr;
        return;
    }
    if (!menu->napRunning)
        return;
    *bootErr = napErr;
    *flags   = NAPP_MENU_NAP | (menu->saverAuto ? NAPP_MENU_SAVER_NEXT : 0);
    menu->saverAuto = false;
}

const char *NabuMenu_Booted(void)
{
    return menu != NULL ? menu->choicePath : "";
}

void NabuMenu_SetMsx(bool moon, uint8_t cpu, uint8_t vdp)
{
    if (menu == NULL)
        return;
    menu->moon     = moon;
    if (!menu->turbo || cpu != 0 || vdp != 0)           // [turbo]'s are that file's only.
    {
        menu->msxCpu = cpu;
        menu->msxVdp = vdp;
    }
    menu->cfgDirty = true;
}

// ---------------------------------------------------------------------------
// Screenshots
// ---------------------------------------------------------------------------
#define SHOT_BANK       5                               // To 9: free (NabuPC.h) but for plugins, which have their own menus.
static volatile uint8_t shotState;
static uint16_t         shotNo;
static uint32_t         shotLen, shotId;

uint8_t *NabuMenu_ShotBuf(t_Z80CPU *cpu)
{
    return &cpu->_z80PSRAM->RAM[SHOT_BANK * MEMORY_PAGE_SIZE];
}

static void shotJob(void *ctx)
{
    char        name[25], path[NMENU_PATH_LEN + 48];
    const char *s = menu->choicePath, *slash = strrchr(s, '/');
    int         n = 0;
    uint32_t    size;
    bool        dir;

    if (slash != NULL)
        s = slash + 1;
    const char *dot = strrchr(s, '.');
    for (; *s != '\0' && s != dot && n < (int)sizeof(name) - 1; s++)
        name[n++] = *s < ' ' || strchr("\\:*?\"<>|#%", *s) != NULL ? '_' : *s;
    while (n > 0 && name[n - 1] == ' ')
        n--;
    name[n] = '\0';
    const char *at = menu->startDir;
    int no = 0;
    do
        snprintf(path, sizeof(path), "%s%sshots/%s %d.bmp", at, at[0] != '\0' ? "/" : "", n > 0 ? name : "shot", ++no);
    while (no < 999 && ESP_fileSize(path, &size, &dir));
    bool ok = ESP_writeFile(path, NabuMenu_ShotBuf((t_Z80CPU *)ctx), (int)shotLen);
    debugf("NabuMenu: screenshot %s%s\r\n", path, ok ? "" : ": not written");
    shotNo = (uint16_t)no;
    __dmb();
    shotState = ok ? NMENU_SHOT_OK : NMENU_SHOT_FAIL;
}

void NabuMenu_ShotSave(t_Z80CPU *cpu, uint32_t len)
{
    t_CoreMsg msg;

    shotState = NMENU_SHOT_FAIL;
    if (menu == NULL)
        return;
    shotLen = len;
    memset(&msg, 0, sizeof(msg));
    msg.type      = MSG_CORE0_JOB;
    msg.context   = &shotLen;
    msg.requestId = ++shotId;
    msg.jobOp.fn  = shotJob;
    msg.jobOp.ctx = cpu;
    shotState     = NMENU_SHOT_BUSY;
    __dmb();
    if (!queue_try_add(&cpu->requestQueue, &msg))
        shotState = NMENU_SHOT_FAIL;
}

// Its answer is taken from the queue, which may have a disk's before it: that goes to the end.
int NabuMenu_ShotState(t_Z80CPU *cpu, int *number)
{
    static uint32_t seen;
    t_CoreMsg       msg;

    *number = shotNo;
    if (shotState == NMENU_SHOT_NONE || seen == shotId)
        return shotState;
    if (queue_try_remove(&cpu->responseQueue, &msg))
    {
        if (msg.type == MSG_JOB_COMPLETE && msg.context == &shotLen)
        {
            if (msg.requestId == shotId)
                seen = shotId;
            return shotState;
        }
        (void)queue_try_add(&cpu->responseQueue, &msg);
    }
    return NMENU_SHOT_BUSY;
}

const uint8_t *NabuMenu_Font(void)
{
    return nabuMenuGlyphs;
}

// A screensaver of All has had its time: the menu is to start the next (NabuMenu_Return, or a native program's
// end). Asked by NabuMenu_PollCB and a native program's idle().
bool NabuMenu_SaverDue(void)
{
    uint32_t until = menu != NULL && !menu->active ? menu->saverUntil : 0;
    if (until == 0 || (int32_t)((uint32_t)(time_us_64() / 1000) - until) < 0)
        return false;
    menu->saverUntil = 0;
    menu->saverAuto  = true;
    debugf("NabuMenu: the screensaver's time is up\r\n");
    return true;
}

uint8_t NabuMenu_PollCB(t_Z80CPU *cpu)
{
    if (menu == NULL)
        return 0;
    if (NabuMenu_SaverDue())
        NabuMenu_Return(cpu);
    NabuHCCA_PollCB(cpu);                               // Attached by us, not by its own interface entry.
    NabuDisk_PollCB(cpu);
    menuCheckJob();
    return 0;
}

uint8_t NabuMenu_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
{
    (void)cpu;
    (void)task;
    (void)param;
    return 0;
}

uint8_t NabuMenu_Init(t_Z80CPU *cpu, t_drvIFConfig *config)
{
    if (config->isPhysical || !NabuPC_OwnsRom())
    {
        debugf("NabuMenu: needs the virtual NABU PC memory map, menu off\r\n");
        return 0;
    }
    if (!NabuHCCA_Install(cpu))
        return 0;

    if (menu == NULL)
    {
        menu = (t_NabuMenu *)calloc(1, sizeof(t_NabuMenu));
        if (menu == NULL)
            return 0;
        favReady   = false;                             // (favs is in .psram too: nothing of it is used before)
        napPath[0] = napErr[0] = '\0';                  // In .psram, which nothing clears but main().
        menu->dirBuf = (char *)malloc(NMENU_DIRBUF_SIZE);
        if (menu->dirBuf == NULL)
        {
            free(menu);
            menu = NULL;
            return 0;
        }
        menu->timeout  = NMENU_DEF_TIMEOUT;
        menu->saverMin = NMENU_DEF_SAVER_MIN;
        menu->cols     = 40;
        menu->msxCpu   = 1;
        menu->msxVdp   = 1;
        menu->moon     = true;                          // FM sound on unless menu.cfg says moonsound=0.
        menu->wide    = -1;
        menu->romwbw  = -1;
        NabuDisk_Init(cpu);
    }
    menuCpu = cpu;
    NabuNet_Init(cpu->_z80PSRAM->RAM);
    menu->list = &cpu->_z80PSRAM->RAM[NABU_MENU_DIR_BANK * MEMORY_PAGE_SIZE];

    const char *path = "nabu";
    if (config->ifParamCount > 0 && config->ifParam != NULL && config->ifParam[0].file != NULL &&
        config->ifParam[0].file[0] != '\0')
        path = config->ifParam[0].file;
    while (*path == '/')
        path++;
    snprintf(menu->startDir, NMENU_DIR_LEN, "%s", path);
    size_t len = strlen(menu->startDir);
    while (len > 0 && menu->startDir[len - 1] == '/')
        menu->startDir[--len] = '\0';

    uint8_t *rom = &cpu->_z80PSRAM->RAM[NABU_MENU_BANK * MEMORY_PAGE_SIZE];
    memset(rom, 0, NABU_MENU_ROM_SIZE);
    memcpy(rom, nabuMenuRom, sizeof(nabuMenuRom));
    for (int blk = 0; blk < MEMORY_PAGE_BLOCKS; blk++)
    {
        cpu->_memAttr[NABU_MENU_BANK][blk].tCycSync = true;
        cpu->_memAttr[NABU_MENU_IPL_BANK][blk].tCycSync = true;
    }

    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
    {
        uint8_t port = idx & 0xFF;
        if (port == NMENU_IO_CMD || port == NMENU_IO_DATA)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc)NabuMenu_IO;
        else if (port == NMENU_IO_BACK)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc)NabuMenu_BackIO;
    }

    NabuMenu_Reset(cpu);
    debugf("NabuMenu: start directory '/%s'\r\n", menu->startDir);
    return 1;
}
