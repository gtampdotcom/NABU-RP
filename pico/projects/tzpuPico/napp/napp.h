// napp.h - the SDK for native RP2350 programs on the NABU picoZ80 (.nap).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
//
// A program is C, built by build.sh (arm-none-eabi-gcc) into a .nap that the boot menu starts like any other file.
// It has: int napp_main(const t_NappApi *api) { ... return 0; } and what is below. No C library but this one: what
// it has of one is here (napp_lib.c).
#ifndef NAPP_H
#define NAPP_H

#include <stddef.h>
#include <stdarg.h>
#include "NabuApp.h"

#ifdef NAPP_HOST                            // Built into the PC build (mame/picoz80native.c) to be tested.
#define NAPP_MAIN   int napp_main(const t_NappApi *api)
#else
#define NAPP_MAIN   __attribute__((used, section(".napp_entry"))) int napp_main(const t_NappApi *api)
#endif

extern const t_NappApi *napp;               // What napp_init() was given.
void napp_init(const t_NappApi *api);       // First thing in napp_main.

// ---------------------------------------------------------------------------
// Of a C library.
// ---------------------------------------------------------------------------
#ifdef NAPP_HOST
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <ctype.h>
#else
void  *memcpy(void *d, const void *s, size_t n);
void  *memmove(void *d, const void *s, size_t n);
void  *memset(void *d, int c, size_t n);
int    memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
char  *strcpy(char *d, const char *s);
char  *strcat(char *d, const char *s);
int    strcmp(const char *a, const char *b);
int    strncmp(const char *a, const char *b, size_t n);
int    strcasecmp(const char *a, const char *b);
char  *strchr(const char *s, int c);
char  *strrchr(const char *s, int c);
int    toupper(int c);
int    tolower(int c);
// More of a C library (the firmware's drivers as plugins use them).
size_t strcspn(const char *s, const char *reject);
size_t strspn(const char *s, const char *accept);
char  *strstr(const char *s, const char *find);
char  *strpbrk(const char *s, const char *accept);
char  *strncpy(char *d, const char *s, size_t n);
char  *strncat(char *d, const char *s, size_t n);
int    strncasecmp(const char *a, const char *b, size_t n);
void  *memchr(const void *s, int c, size_t n);
int    atoi(const char *s);
long   atol(const char *s);
long   strtol(const char *s, char **end, int base);
unsigned long strtoul(const char *s, char **end, int base);
int    abs(int v);
long   labs(long v);
void   qsort(void *base, size_t n, size_t size, int (*cmp)(const void *, const void *));
void  *bsearch(const void *key, const void *base, size_t n, size_t size, int (*cmp)(const void *, const void *));
int    isdigit(int c);
int    isxdigit(int c);
int    isalpha(int c);
int    isalnum(int c);
int    isspace(int c);
int    isupper(int c);
int    islower(int c);
int    isprint(int c);
int    ispunct(int c);
int    iscntrl(int c);
int    sprintf(char *out, const char *fmt, ...);
char  *strtok(char *s, const char *delim);
int    sscanf(const char *in, const char *fmt, ...);      // %d %i %u %x %o %c %s %[...] %n, widths, *, hh h l ll.
int   *__errno(void);                                     // errno.h's errno.
// %s %c %d %u %x %X %%, with l, a width, '-' and '0'.
int    vsnprintf(char *out, size_t size, const char *fmt, va_list ap);
int    snprintf(char *out, size_t size, const char *fmt, ...);
#endif
// A copy that always ends in 0, at most size - 1 characters.
void   napp_strlcpy(char *d, const char *s, size_t size);

// A heap in api->mem, for what napp_init() leaves of it: blocks are not given back but all at once.
void  *napp_alloc(size_t n);
void   napp_free_all(void);
size_t napp_left(void);                 // What napp_alloc() can still give.

// ---------------------------------------------------------------------------
// The screen: text mode, the menu's font. 40 columns, or 80 on an F18A or a PICO9918 when the menu has 80.
// Characters 80h-FFh are 00h-7Fh inverted. What is drawn goes to a copy first; con_show() sends what changed.
// ---------------------------------------------------------------------------
#define CON_ROWS    24
void con_init(int cols);                    // 0: as the menu.
int  con_cols(void);
void con_clear(void);
void con_at(int x, int y);
void con_putc(int c);
void con_puts(const char *s);
void con_printf(const char *fmt, ...);
void con_inverse(int on);                   // What is written after it.
void con_fill(int x, int y, int w, int c);  // w characters c from (x, y).
void con_text(int x, int y, int w, const char *s);  // s at (x, y), cut or filled with spaces to w.
void con_show(void);
// Colours, as the boot menu's, on an F18A or a PICO9918 (each position its own: R50 bit 1, from the first call):
// foreground << 4 | background for what is written after it. True if the screen has them; a TMS9918A has not
// (its text mode has one pair), and what is written is white on black as before.
int  con_colour(int c);
// For a menu of a program (napp_help() has it): as con_init(), but a TMS9918A has the colours too, as a picture (Graphics II).
// The program's screen after it needs all of the VDP's registers and memory again.
void con_init_menu(int cols);
void con_menu_end(void);                    // After it: the screen off, its registers as they were.
void con_help(int y, const char *s);        // A line of help at row y: the keys, before a ':', in cyan.
#define CON_NORMAL  0xF1                    // white on black
#define CON_SELECT  0x71                    // cyan: with con_inverse(1), the menu's selection bar
#define CON_TITLE   0xB1                    // light yellow
#define CON_GREY    0xE1
#define CON_RED     0x91                    // light red
#define CON_GREEN   0x31                    // light green
#define CON_BLUE    0x51                    // light blue
#define CON_MAGENTA 0xD1

// ---------------------------------------------------------------------------
// Keys: K_x for the arrows and those like them, else the character. 0: none.
// ---------------------------------------------------------------------------
enum { K_UP = 0x100, K_DOWN, K_LEFT, K_RIGHT, K_YES, K_NO, K_FWD, K_BACK };
#define K_ENTER     13
#define K_ESC       27
#define K_TAB       9
#define K_DEL       127
#define K_BS        8
int  key_get(void);                         // Calls idle().
int  key_wait(void);                        // Until there is one.
void key_any(void);                         // Until any key, or joystick 1 or its button (one held before does not count).
void napp_say(const char *title, const char *line1, const char *line2);     // Why it ends: a screen of it, and key_any().
// ---------------------------------------------------------------------------
// The joysticks: n 0 or 1, NAPP_JOY_x (0 with firmware older than the call). key_joy(true): key_get() gives
// joystick 1 too, its directions as K_LEFT/K_RIGHT/K_UP/K_DOWN and the button as K_ENTER, held ones again
// after 0.4 s.
// ---------------------------------------------------------------------------
int  joy_get(int n);
void key_joy(bool on);
// For a menu in a game: key_menu(true) is key_joy(true), and a Master System pad's button 2 is K_ESC. What is held then
// is no press. key_menu(false): as it was before, once the button is up (a second at most), so that it is none in the game.
void key_menu(bool on);

// ---------------------------------------------------------------------------
// Interrupts and the firmware itself (t_NappApi has what each does). On firmware older than them: -1, false, NULL;
// napp_lock() 0. The firmware undoes timers and interrupts when the program ends.
// ---------------------------------------------------------------------------
int      napp_timer(uint32_t hz, void (*fn)(void *ctx), void *ctx);    // fn hz times a second, in an interrupt.
void     napp_timer_stop(int timer);
uint32_t napp_lock(void);                                              // Interrupts off ...
void     napp_unlock(uint32_t saved);                                  // ... and as they were.
bool     napp_irq(int irq, void (*handler)(void));                     // NULL: as it was.
void    *napp_sym(const char *name);                                   // The firmware's function or data.
bool     napp_core0(void (*fn)(void *ctx), void *ctx);                 // fn on Core 0, waited for.

// The menu (t_NappApi.boot and the rest): napp_boot() ends the program and the firmware boots path (a file, or
// "*hcca", "*rom", "*floppy", "*harddisk", "*romwbw", "*saver", "*last", "*builtin"); false: not taken, or older
// firmware. napp_opens(): what opens a file (NULL nothing). napp_boot_err(): why the boot() before this start could
// not be ("" none). napp_menu_flags(): NAPP_MENU_x (0 on older firmware).
bool        napp_boot(const char *path);
const char *napp_opens(const char *path);
const char *napp_boot_err(void);
uint8_t     napp_menu_flags(void);

// Help and settings on TV/NABU (every emulator should have them): napp_help_asked() is true once for each press
// (false on older firmware). Once a program calls it, TV/NABU no longer ends it: its menu needs a way out (Quit). napp_help() shows the program's title, its settings (each: a name, its value now, a
// change by -1 or +1), Back and Quit, then the help's lines (NULL ended, 38 characters at most: 40 columns on a
// TMS9918A), the sound silenced. NAPP_HELP_BACK: back to the program, which must put its screen back (the VDP's
// memory and registers are the help's now); NAPP_HELP_QUIT: it should end.
typedef struct
{
    const char  *name;
    const char *(*value)(void);
    void        (*change)(int dir);
} t_NappSetting;
// The program's picture for napp_help()'s "Save a screenshot" (S), which is there once napp_shot() was called. get fills
// in: w (at most NAPP_SHOT_W) and h, line: the w dots of line y (0 the top), 0RGB, 4 bits each; work: 16K or more the menu may
// write over. false: no picture now. folder: name it after napp->file's folder, not the file. It is a .bmp in shots/ in
// the menu's folder. napp_shot_save(): that, for a program with a menu of its own; what to say ("Saved: Zelda 1.bmp").
typedef struct
{
    int      w, h;
    void     (*line)(int y, uint16_t *rgb);
    uint8_t  *work;
    bool     folder;
    const char *file;           // Named after this file (napp->file if NULL).
} t_NappShot;
#define NAPP_SHOT_WORK      0x4000
#define NAPP_SHOT_W         1024
void        napp_shot(bool (*get)(t_NappShot *shot));
const char *napp_shot_save(void);

#define NAPP_HELP_BACK      0
#define NAPP_HELP_QUIT      1
bool napp_help_asked(void);

// Settings kept on the card for the program, in a file named as the .nap with .cfg (plugins/a26.cfg): lines of
// name=number. napp_cfg_get: the number, def if it is not there; napp_cfg_set: changed, and the file written.
int  napp_cfg_get(const char *name, int def);
bool napp_cfg_set(const char *name, int value);
int  napp_help(const char *title, const char *const *help, const t_NappSetting *set, int nset);
void napp_help_close(void);                                             // From a setting's change(): back to the program after it.

// The HCCA, buffered by the firmware's interrupt (false/0 on older firmware: use in()/out(), or rn_*, which does).
bool     hcca_open(void);
void     hcca_close(void);
int      hcca_read(void *buf, int max);                                // What came, at most max.
int      hcca_write(const void *buf, int len);                         // Queued, at most hcca_room().
int      hcca_avail(void);
int      hcca_room(void);

// ---------------------------------------------------------------------------
// The SD card: a folder's entries, all of them (as many as fit), in order: folders first, then by name.
// ---------------------------------------------------------------------------
int  napp_dir(const char *dir, t_NappDirEnt *out, int max);
void napp_sort(t_NappDirEnt *e, int n);

// ---------------------------------------------------------------------------
// RetroNET on the HCCA: the network adapter's file store (DJ Sures' NABU Internet Adapter). Paths there have
// '\' between folders. Each returns false (or -1) if the adapter did not answer in time.
// ---------------------------------------------------------------------------
#define RN_NONE     0xFF
void rn_init(void);
bool rn_list(const char *path, const char *wild, uint8_t flags, uint16_t *count);      // flags: 1 files, 2 folders.
bool rn_item(uint16_t index, t_NappDirEnt *e);                                          // Of the last list.
bool rn_size(const char *name, int32_t *size);                                          // -1: not there.
bool rn_open(const char *name, bool write, uint8_t *handle);
bool rn_read(uint8_t handle, uint32_t at, void *buf, uint16_t len, uint16_t *got);
bool rn_append(uint8_t handle, const void *buf, uint16_t len);
bool rn_close(uint8_t handle);
bool rn_handle_size(uint8_t handle, int32_t *size);
bool rn_delete(const char *name);
bool rn_mkdir(const char *name);
bool rn_rmdir(const char *name);
bool rn_dir_exists(const char *name, bool *yes);
bool rn_move(const char *from, const char *to);

#endif
