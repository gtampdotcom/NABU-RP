/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuMenu.h
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - boot menu (SD card browser, real network adapter)
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUMENU_H
#define NABUMENU_H

#include "intercore.h"
#include "drivers/NABU/NabuPC.h"

// Ports, decoded only while the menu is up (low 8 bits).
#define NMENU_IO_CMD            0x30    // W: command, R: status.
#define NMENU_IO_DATA           0x31    // W: argument bytes (the last two count), R: result stream.

// Commands (menu/nabumenu.asm).
#define NMENU_CMD_OPEN          1       // Job: list the last directory, at first as saved. Read the saved choice.
#define NMENU_CMD_ENTER         2       // Job: go into folder entry [arg].
#define NMENU_CMD_UP            3       // Job: go to the parent folder.
#define NMENU_CMD_ENTRY         4       // Stream: entry [arg]: type, icon (nabumenu.asm), display name.
#define NMENU_CMD_INFO          5       // Stream: entry count (16 bit), timeout, saved type, saved name, path.
#define NMENU_CMD_HCCA          6       // Job: choose the real adapter.
#define NMENU_CMD_FILE          7       // Job: choose file entry [arg]. Stream when done: 1 = fast boot.
#define NMENU_CMD_LAST          8       // Job: choose the saved choice. Stream as FILE.
#define NMENU_CMD_ERR           9       // Stream: text of the last error.
#define NMENU_CMD_ROM           10      // Job: choose the motherboard's ROM. Stream: 2 = failed, see ERR.
#define NMENU_CMD_POS           11      // The cursor is on entry [arg].
#define NMENU_CMD_TOP           12      // The first entry on the screen is [arg].
#define NMENU_CMD_SEEK          13      // Stream: where the cursor should be, and the first entry on the screen (16 bit).
#define NMENU_CMD_FIND          14      // The key [arg] was pressed: put the cursor on the name typed so far. Stream: as SEEK.
#define NMENU_CMD_GO            0x0F    // Map the IPL and apply the choice. Issued from RAM, then JP 0.
                                        // Fast boot: put the segment in RAM. Issued with the ROM out.
#define NMENU_CMD_CFG           0x10    // Stream: the columns (40, 80), 1 if 80 columns can be shown, the physical
                                        // devices to boot (bit 0 the floppy card, 1 the hard disk card, 2 RomWBW).
#define NMENU_CMD_SET           0x11    // [arg]: low byte the columns, or with high byte 1 the autoboot's seconds.
                                        // Job: save them in menu.cfg.
#define NMENU_CMD_FONT          0x12    // Stream: 128 bytes of the glyphs from [arg] x 128 (NabuMenuRom.h).
#define NMENU_CMD_HW            0x13    // Stream: the main menu's title (with the version), the bootloader, then the
                                        // CPU, RAM, video and slots: six lines of text, each ending in 0 (empty = none).
#define NMENU_CMD_PHYS          0x14    // Job: choose physical device [arg] (NMENU_BOOT_FLOPPY on). Stream: as ROM.
#define NMENU_CMD_SAVER         0x15    // The screensaver, by [arg]'s high byte. 0: stream its wait in seconds (16 bit,
                                        // 0 = none), the minutes (0 = 30 seconds), its name ("off"). 1: the minutes = low
                                        // byte, job: save. 2: job: the next (low byte 1) or previous (FFh) file in
                                        // NMENU_SAVER_DIR, saved. 3: job: boot it, not as the last choice; NAME.f18a.EXT
                                        // instead of NAME.EXT if there is one and an F18A or a PICO9918. Stream as FILE.
#define NMENU_CMD_RESUME        0x16    // Stream: 1 if the browser was left for a program (a file of it, or the
                                        // screensaver started in it, [3,1] above): back to it after the reset. Once.
#define NMENU_CMD_PAGE          0x17    // Stream: the browser's row 0: the title, the folder, "n/m" the cursor's page (NMENU_ROWS a page).
#define NMENU_CMD_UNZIP         0x18    // Job: U in the browser. A .zip at the cursor is unpacked into a folder of its name;
                                        // on anything else it is FIND of "u".
#define NMENU_CMD_NET           0x1A    // Job: Network files (NabuNet.h's program): as ROM. No card needed.
#define NMENU_CMD_NAP           0x19    // Job, the menu's first, before it shows anything: what the menu program (menu.nap)
                                        // asked for (NabuMenu_Boot), else NMENU_NAP_FILE in the start directory, checked
                                        // as FILE; then GO. With a job running: after it. Failed (no menu.nap, off, or
                                        // the card not ready for 5 s; stream 3: not ready yet, ask again): the menu.
#define NMENU_CMD_PROG          0x1B    // Stream, with a job running too: how far the reading of a folder is ("" = none is).
#define NMENU_CMD_STOP          0x1C    // Stop reading the folder: what there is so far is shown.
#define NMENU_CMD_ITEMS         0x1D    // [arg]: the main menu's line with the cursor, high byte 1: the last choice is known. Stream:
                                        // the line it is on now, how many there are, that line's kind (NabuMenuFav.inl).
#define NMENU_CMD_ITEM          0x1E    // Stream: row [arg] of them (menuItemRow).
#define NMENU_CMD_FAV           0x1F    // Job: the favourite with the cursor: a file as LAST, a folder as ENTER.
#define NMENU_CMD_STAR          0x20    // Job: entry [arg] of the browser on the main menu.
#define NMENU_CMD_MMKEY         0x21    // Job: key [arg] on the Settings' Main menu page. Stream: 1 done, 2 to the browser.
#define NMENU_CMD_MMROW         0x22    // Stream: row [arg] of that page.
#define NMENU_NAP_FILE          "menu.nap"
#define NMENU_IO_BACK           0x2D    // W: A5h, a program is done (a screensaver): back to the menu.

#define NMENU_ST_OK             0
#define NMENU_ST_BUSY           1
#define NMENU_ST_ERR            2

#define NMENU_TRAMP             0xF000  // Where the menu issues GO from (nabumenu.asm TRAMP).
#define NMENU_ROWS              22      // Of entries on the screen (nabumenu.asm ROWS), rows 1-22.
#define NMENU_NAME_LEN          104     // Longer names are not listed, nor any whose path is over NMENU_PATH_LEN.
#define NMENU_PATH_LEN          MAX_IC_FILENAME_LEN
#define NMENU_DIR_LEN           (NMENU_PATH_LEN - 16)   // Leaves room for "/xxxxxx.nabu" of other segments.
#define NMENU_DIRBUF_SIZE       8193    // One listing page and its terminator.
#define NMENU_FIND_US           1200000 // A key after that starts another name.
#define NMENU_INSTANT           1       // As the timeout: the last choice at once, no menu (menu.cfg: timeout=instant),
#define NMENU_HOLD_MS           30000   // How long after it TV/NABU let go still is for the menu.
#define NMENU_INSTANT_MS        700     // but not sooner than this after the start: time for TV/NABU to stop it.
#define NMENU_DEF_TIMEOUT       10      // Autoboot seconds when menu.cfg does not say.
#define NMENU_SAVER_DIR         "screensavers"  // In the start directory: what the screensaver can be.
#define NMENU_SAVER_RANDOM      "*random"       // saver=: one of them at random each time,
#define NMENU_SAVER_ALL         "*all"          // or each in turn, NMENU_SAVER_ALL_MS each, till a key.
#define NMENU_SAVER_ALL_MS      30000
#define NMENU_DEF_SAVER_MIN     5       // Its wait when menu.cfg does not say.

enum { NMENU_ENT_FILE = 0, NMENU_ENT_DIR, NMENU_ENT_PARENT, NMENU_ENT_TOOBIG };
enum { NMENU_BOOT_NONE = 0, NMENU_BOOT_HCCA, NMENU_BOOT_FILE, NMENU_BOOT_FLOPPY, NMENU_BOOT_HARD, NMENU_BOOT_ROMWBW,
       NMENU_BOOT_ROM };                // FLOPPY-ROMWBW: the physical cards. ROM: the motherboard's

typedef struct
{
    bool            active;                     // Menu on screen: ports decoded, menu ROM mapped.
    bool            busy;                       // A Core 0 job is running. It owns dir..err meanwhile.
    volatile bool   jobOk;
    bool            failed;                     // Last command failed.
    uint8_t         op;                         // Command the job serves.
    uint8_t         choice;                     // NMENU_BOOT_x armed for GO.
    char            choicePath[NMENU_PATH_LEN];
    uint32_t        fastLen;                    // Segment in the adapter's buffer for a fast boot, 0 = none.
    uint32_t        romLen;                     // IPL ROM in the adapter's buffer, 0 = none.
    uint32_t        msxLen;                     // MSX cartridge at NMSX_CART, 0 = none.
    bool            ownBios;                    // And its BIOS at NMSX_BIOS.
    uint32_t        conLen;                     // ColecoVision or SG-1000 cartridge at NMSX_CART, 0 = none.
    bool            agi;                        // It is an AGI game: a zip at NMSX_CART, or its files at NAGI_FILES.
    bool            gaunt;                      // It is Gauntlet: its image at NGAUNT_IMG.
    bool            plugin;                     // A plugin opens it (kind=): the .nap and the file at NMSX_CART.
    uint8_t         disk;                       // A NABU disk image (NabuDisk.c), booted from 1 the floppy, 2 the hard disk.
    char            gamePath[NMENU_PATH_LEN];   // What is booted: the choice, or the game in a zip as if in its folder.

    uint8_t         arg[2];
    uint8_t         stream[160];
    uint8_t         streamLen, streamPos;

    char            startDir[NMENU_PATH_LEN];   // No leading or trailing '/', "" = card root.
    char            dir[NMENU_PATH_LEN];
    char            newDir[NMENU_PATH_LEN];
    uint8_t         *list;                      // PSRAM: the folder as the ESP32 lists it, and at its end, sorted, where
    uint32_t        *at;                        // each name shown is in it (NabuMenuList.inl).
    volatile uint32_t listRead;                 // So many files read,
    volatile bool   listing, stopList;          // while it is read; to stop.
    bool            listCut;                    // Not all of the folder: stopped, no room or no answer.
    uint16_t        listLong;                   // So many are not shown, whose names or paths are too long.
    bool            listKept;                   // The list is that kept on the card.
    uint16_t        count;
    uint16_t        sel, top;                   // The cursor and the first entry on the screen. They
    char            selName[NMENU_NAME_LEN];    // and dir survive a reset. "" = none.
    char            savedAt[NMENU_PATH_LEN];    // As in menu.cfg.
    char            find[16];                   // The name typed so far,
    uint64_t        findTime;                   // and when.
    bool            opened;
    char            *dirBuf;

    uint8_t         lastType;                   // Saved choice.
    char            lastPath[NMENU_PATH_LEN];
    uint8_t         timeout;
    bool            cfgRead;
    uint8_t         cols;                       // Of the screen, as menu.cfg says: 40 or 80.
    int8_t          wide;                       // An F18A or a PICO9918 shows 80 columns: -1 = not known yet.
    uint8_t         vdp, vdpVer[3];             // Which (NF18_*), its version (NabuF18A_Identify), when wide is known.
    int8_t          romwbw;                     // A RomWBW card's UART answers: -1 = not known yet.
    uint8_t         phys;                       // The physical devices to boot, as NMENU_CMD_CFG.
    char            saver[NMENU_NAME_LEN];      // The screensaver: a file in NMENU_SAVER_DIR, "" = none,
    bool            moon;                       // An MSX has a MoonSound, its FM on the AY (menu.cfg moonsound=0: not).
    bool            nabuMax, turbo;             // NABU programs not held to 3.58 MHz: menu.cfg nabuspeed=max, [turbo] in the name.
    uint8_t         msxCpu, msxVdp;             // The MSX2's speed (menu.cfg msxspeed=, msxvdp=): 1..., 0 max.
    bool            cfgDirty;                   // Changed outside the menu (the MSX2's menu): menu.cfg at the next job.
    uint8_t         saverMin;                   // started after so many minutes without a key, 0 = 30 seconds.
    uint8_t         saverOp;                    // What NMENU_CMD_SAVER's job does (its high byte),
    int8_t          saverDir;                   // and which way it steps.
    uint8_t         saverNext;                  // NMENU_SAVER_ALL: the next one's place (random: the last one's).
    bool            saverTimed;                 // The one being booted is ended by time (NMENU_SAVER_ALL),
    volatile bool   saverAuto;                  // and was: the menu starts the next at once (NMENU_CMD_SAVER [0,0]).
    volatile uint32_t saverUntil;               // When the one running ends (ms, time_us_64() / 1000), 0 = not.
    uint8_t         resume;                     // NMENU_CMD_RESUME's answer: 1 the browser, 2 the Settings' screensaver.
    bool            zipPlugin;                  // The game in the zip is its plugin's (NabuNative_SetFile).
    bool            napRunning;                 // menu.nap is running as the menu (NMENU_CMD_NAP),
    bool            napOff;                     // it ended by itself (or could not start): this menu until power off,
    bool            napSkip;                    // it asked for this menu ("*builtin"), once,
    bool            napRetry;                   // the card was not ready for NMENU_CMD_NAP,
    bool            napWanted;                  // NMENU_CMD_NAP came with a job running: after it.
    bool            netResume;                  // Back to Network files: what it booted has ended, or the NABU was reset,
    bool            netRunning;                 // it is being started: napErr is its bootErr.
    bool            autoDue;                    // Started by power or reset, not by a program's end: NMENU_INSTANT may boot,
    bool            back;                       // (NabuMenu_Return: the next start is a program's end)
    bool            autoGo;                     // what is started is that (NabuMenu_HoldLook),
    bool            autoWait;                   // it is ready and waits for its time,
    uint32_t        startMs;                    // since the menu's first command (ms), 0 = none yet.
    bool            napStop;                    // NMENU_CMD_NAP's argument: TV/NABU was pressed.
    uint32_t        napT0;                      // The first NMENU_CMD_NAP since the reset (ms), 0 = none.
    const char      *err;
} t_NabuMenu;

uint8_t NabuMenu_Init(t_Z80CPU *cpu, t_drvIFConfig *config);

// For native programs: the menu's folder, its screen (as NMENU_CMD_CFG, wide -1 not known), its font (256 x 8).
const char *NabuMenu_StartDir(void);
void NabuMenu_Screen(uint8_t *cols, int8_t *wide, uint8_t *vdp);
const uint8_t *NabuMenu_Font(void);
// For Network files (t_NappApi.netInfo): NNET_x in NabuApp.h.
const char *NabuMenu_NetInfo(const char *path, int what);
// A screenshot: a file made at ShotBuf (256K) is written on Core 0 to shots/ beside menu.cfg, with the program's name and
// a number. The state: asked for again and again till it is not NMENU_SHOT_BUSY; its number then.
enum { NMENU_SHOT_NONE = 0, NMENU_SHOT_BUSY, NMENU_SHOT_OK, NMENU_SHOT_FAIL };
#define NMENU_SHOT_MAX          0x50000
uint8_t *NabuMenu_ShotBuf(t_Z80CPU *cpu);
void NabuMenu_ShotSave(t_Z80CPU *cpu, uint32_t len);
int  NabuMenu_ShotState(t_Z80CPU *cpu, int *number);
void NabuMenu_SetMsx(bool moon, uint8_t cpu, uint8_t vdp);  // The MSX's menu's: kept in menu.cfg at the menu's next job.
const char *NabuMenu_Booted(void);         // The file chosen last.
uint8_t NabuMenu_Reset(t_Z80CPU *cpu);
uint8_t NabuMenu_PollCB(t_Z80CPU *cpu);
uint8_t NabuMenu_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);
void    NabuMenu_Return(t_Z80CPU *cpu);         // A program is done (a screensaver): back to the menu.
// After an instant autoboot: TV/NABU held since before the picoZ80 ran. The keyboard says so only when it is let go: that
// with no press before it is the menu (NabuMenu_Held, each byte of the keyboard's while NabuMenu_HoldLook; true: it was).
extern volatile bool NabuMenu_HoldLook;
bool NabuMenu_Held(uint8_t b);
extern bool NabuMenu_SaverOn;                  // A screensaver runs: NABU_CTRL_VIDEO stays on, whatever it writes.
bool    NabuMenu_SaverDue(void);                // A screensaver of "All" has had its time: go back to the menu.
// The menu program (menu.nap) and any native program: boot path next (t_NappApi.boot's), what would open a file
// (t_NappApi.opens), and for menu.nap at its start why its boot before failed and NAPP_MENU_x.
bool        NabuMenu_Boot(const char *path);
const char *NabuMenu_Opens(const char *path);
void        NabuMenu_NapInfo(const char **bootErr, uint8_t *flags);

#endif  // NABUMENU_H
