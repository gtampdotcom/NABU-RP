/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuDoom.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - Doom, from a WAD on the SD card, with an F18A or a PICO9918
//
//                  The engine is doomgeneric (https://github.com/ozkl/doomgeneric), which is Chocolate Doom's:
//                  (c) 1993-1996 id Software, Inc., (c) 2005-2014 Simon Howard and others, under the GNU GPL,
//                  version 2 or later (doom/COPYING). Its files are in doom/, all in this one file: the
//                  plugin's RAM is this file's (main_memmap_partition_*.ld). What the NABU changed in them is
//                  marked "NABU:".
//
//                  Here is what doomgeneric leaves to a port: the picture (320x200 to 256x200, a column in five
//                  left out), the keyboard and the joysticks, the time, and the files, which are read from the
//                  SD card by Core 0. Its memory is the PSRAM's, all from the MSX cartridge's banks on.
//
//                  Sound: the effects as samples on the AY's channel C, the music's notes as its tones.
//
//                  Keys: the arrows or a joystick move, its button or NO fires, YES or the space bar opens,
//                  >>> and <<< step aside, SYM runs (or stops running), 1-7 the weapons, TAB the map, ESC or
//                  TV/NABU the menu, GO (RETURN) chooses.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifdef NAPP_PLUGIN                                     // Built into a .nap (napp/doom): napp_fw.h is the firmware.
#include "napp_fw.h"
#include <stdio.h>                                      // Before its macros, as in the firmware: the engine's own.
#include <stdlib.h>
#include <stdarg.h>
#include <inttypes.h>
#include <limits.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/stat.h>
#include "drivers/NABU/NabuDoom.h"
#else
#include "Z80CPU.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stdint.h>
#include <inttypes.h>
#include <limits.h>
#include <ctype.h>
#include <math.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <pico/stdlib.h>

#include "hardware/irq.h"
#include "hardware/sync.h"
#include "hardware/timer.h"

#include "intercore.h"
#include "drivers/NABU/NabuMenu.h"
#include "ESP.h"
#include "drivers/NABU/NabuPC.h"
#include "drivers/NABU/NabuConsole.h"
#include "drivers/NABU/NabuF18A.h"
#include "drivers/NABU/NabuDoom.h"
#endif

#ifndef NABU_HOST
#define DOOM_HOT        __attribute__((section(".time_critical.doom")))
#else
#define DOOM_HOT
#endif

#define PIC_COLOURS     256
#define PIC_PIX         uint8_t
#define PIC_KEEP                                        // Tiles that must have names of their own: the intermission's text.
#define PIC_REUSE                                       // Tiles of one pattern share a name: a frame has more tiles than there are names.
#ifdef NFW_QUEUE
#define PIC_DEFER                                       // What is seen changes in the blank (NabuPic.inl picCommit, picOut).
#define PIC_OUT
#define PIC_SCHED_WAIT                                  // Its own time: a big picture goes out all at once, with the screen.
#endif
#include "NabuPic.inl"

#define DOOM_W          320
#define DOOM_H          200
#define DOOM_TOP        24                              // 200 lines from a tile row: else there is a row of tiles more, half black.
#define DOOM_KEYS       64
#define DOOM_HOLD_MS    160                             // A key that sends no release: held so long after its last byte.
#define DOOM_SAVE_MAX   (256 * 1024)
#define DOOM_FILES      4

static bool       doomOn, doomBegin, doomHalt, doomStarted;
static const char *doomErr;
static t_Z80CPU  *doomCpu;
static uint32_t   doomFrames, doomTics, doomDrawn;
static char       doomPath[MAX_IC_FILENAME_LEN], doomFolder[MAX_IC_FILENAME_LEN];
static char       doomErrText[120];
#ifdef NABU_HOST
static uint32_t   doomSleptMs;
#else
static uint64_t   doomT0;
#endif

static void doomLog(const char *text)
{
    debugf("NabuDoom: %s\r\n", text);
#ifdef NABU_HOST
    extern void NabuHost_Log(const char *text);
    NabuHost_Log(text);
#endif
}

bool NabuDoom_IsGame(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && strcasecmp(dot, ".wad") == 0;
}

// Look at the keyboard: a byte takes 1.4 ms, the engine's loops can take longer.
static DOOM_HOT void doomPoll(void)
{
    if (doomCpu != NULL)
        NabuConsole_Idle(doomCpu);
}

// ---------------------------------------------------------------------------
// The SD card. Only Core 0 may use it: a job for it, and wait.
// ---------------------------------------------------------------------------
enum { DJ_READ, DJ_SIZE, DJ_WRITE };
typedef struct
{
    uint8_t   op;
    bool      ok;
    char      path[MAX_IC_FILENAME_LEN];
    uint32_t  at, len;
    uint8_t  *buf;
    int       got;
    uint32_t  id;
} t_DoomJob;
static t_DoomJob doomJob;

static void doomJobRun(void *ctx)
{
    t_DoomJob *j = ctx;
    bool       dir = false;
    switch (j->op)
    {
    case DJ_READ:
        j->got = ESP_readFileAt(j->path, j->at, j->buf, j->len);
        j->ok  = j->got >= 0;
        break;
    case DJ_SIZE:
        j->ok = ESP_fileSize(j->path, &j->len, &dir) && !dir;
        break;
    case DJ_WRITE:
        j->ok = ESP_writeFile(j->path, j->buf, (int)j->len);
        break;
    }
    __dmb();
}

static bool doomJobDo(void)
{
    t_Z80CPU *cpu = doomCpu;
    for (int tries = 0; tries < 3; tries++)
    {
        t_CoreMsg msg;
        memset(&msg, 0, sizeof(msg));
        msg.type      = MSG_CORE0_JOB;
        msg.context   = &doomJob;
        msg.requestId = ++doomJob.id;
        msg.jobOp.fn  = doomJobRun;
        msg.jobOp.ctx = &doomJob;
        doomJob.ok    = false;
        __dmb();
        if (!queue_try_add(&cpu->requestQueue, &msg))
            continue;
        uint64_t until = time_us_64() + 4000000;
        while (time_us_64() < until)
        {
#ifdef NABU_HOST
            NabuHost_Core0();
#endif
            doomPoll();
            if (!queue_try_peek(&cpu->responseQueue, &msg) || msg.type != MSG_JOB_COMPLETE)
            {
#ifndef NABU_HOST
                tight_loop_contents();
#endif
                continue;
            }
            queue_try_remove(&cpu->responseQueue, &msg);        // Nothing else is waiting while a game runs.
            if (msg.context == &doomJob && msg.requestId == doomJob.id)
            {
                __dmb();
                return doomJob.ok;
            }
        }
    }
    return false;
}

// The WAD's folder, or a file in it; any other is put there, by its name (the saved games: "./.savegame/doomsav0.dsg").
static void doomJobPath(const char *name)
{
    size_t      n     = strlen(doomFolder);
    const char *slash = strrchr(name, '/');
    if (n > 0 && strncmp(name, doomFolder, n) == 0 && name[n] == '/')
        snprintf(doomJob.path, sizeof(doomJob.path), "%s", name);
    else if (n == 0)                                    // The WAD is at the top.
        snprintf(doomJob.path, sizeof(doomJob.path), "%s", slash != NULL ? slash + 1 : name);
    else
        snprintf(doomJob.path, sizeof(doomJob.path), "%s/%s", doomFolder, slash != NULL ? slash + 1 : name);
}

// ---------------------------------------------------------------------------
// Memory: the PSRAM from NDOOM_BANK, given out from the bottom. What is freed is only taken back if it was the last.
// ---------------------------------------------------------------------------
static uint8_t *doomHeap, *doomHeapTop, *doomHeapEnd;
#define DOOM_RESERVE    (512 * 1024)                    // Left over from the zone for what is allocated after it.

static void *doomMalloc(size_t n)
{
    n = (n + 7) & ~(size_t)7;
    if (doomHeapTop == NULL || n > (size_t)(doomHeapEnd - doomHeapTop) - 8)
        return NULL;
    uint32_t *h = (uint32_t *)doomHeapTop;
    h[0] = (uint32_t)n;
    doomHeapTop += n + 8;
    return h + 2;
}

static void doomFree(void *p)
{
    if (p == NULL)
        return;
    uint32_t *h = (uint32_t *)p - 2;
    if ((uint8_t *)p + h[0] == doomHeapTop)
        doomHeapTop = (uint8_t *)h;
}

static void *doomCalloc(size_t a, size_t b)
{
    void *p = doomMalloc(a * b);
    if (p != NULL)
        memset(p, 0, a * b);
    return p;
}

static void *doomRealloc(void *p, size_t n)
{
    if (p == NULL)
        return doomMalloc(n);
    uint32_t *h = (uint32_t *)p - 2;
    size_t    had = h[0];
    if ((uint8_t *)p + had == doomHeapTop)              // The last: it grows where it is.
    {
        n = (n + 7) & ~(size_t)7;
        if (n > (size_t)(doomHeapEnd - (uint8_t *)p))
            return NULL;
        h[0] = (uint32_t)n;
        doomHeapTop = (uint8_t *)p + n;
        return p;
    }
    void *q = doomMalloc(n);
    if (q != NULL)
        memcpy(q, p, had < n ? had : n);
    return q;
}

static char *doomStrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char  *p = doomMalloc(n);
    if (p != NULL)
        memcpy(p, s, n);
    return p;
}

int DG_ZoneSize(void)
{
    return (int)((doomHeapEnd - doomHeapTop) - DOOM_RESERVE) & ~0xFFFF;
}

// ---------------------------------------------------------------------------
// stdio, for the engine: files are read from the SD card; only saved games are written, when they are closed (or
// renamed: the engine writes a temporary file first). What it prints is logged.
// ---------------------------------------------------------------------------
typedef struct
{
    bool      used, write;
    char      name[MAX_IC_FILENAME_LEN];
    uint32_t  pos, size;
    uint8_t  *buf;
} t_DoomFile;
static t_DoomFile doomFiles[DOOM_FILES], doomStd;
static uint8_t   *doomSaveBuf;
static char       doomPending[MAX_IC_FILENAME_LEN];      // The temporary file that a rename writes.
static uint32_t   doomPendingLen;
static char       doomLine[128];
static int        doomLineLen;

static void doomOut(const char *s, int n)
{
    for (int i = 0; i < n; i++)
    {
        char c = s[i];
        if (c == '\n' || doomLineLen >= (int)sizeof(doomLine) - 1)
        {
            doomLine[doomLineLen] = 0;
            if (doomLineLen > 0)
            {
                doomLog(doomLine);
                snprintf(doomErrText, sizeof(doomErrText), "%s", doomLine);     // An error is the last line.
            }
            doomLineLen = 0;
            if (c == '\n')
                continue;
        }
        if (c != '\r' && c != '\b')
            doomLine[doomLineLen++] = c;
    }
}

static int doomVprintf(const char *fmt, va_list ap)
{
    char buf[256];
    int  n = vsnprintf(buf, sizeof(buf), fmt, ap);
    doomOut(buf, n < 0 ? 0 : n >= (int)sizeof(buf) ? (int)sizeof(buf) - 1 : n);
    return n;
}

static int doomPrintf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = doomVprintf(fmt, ap);
    va_end(ap);
    return n;
}

static int doomFprintf(t_DoomFile *f, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = doomVprintf(fmt, ap);
    va_end(ap);
    (void)f;
    return n;
}

static int doomVfprintf(t_DoomFile *f, const char *fmt, va_list ap)
{
    (void)f;
    return doomVprintf(fmt, ap);
}

static int doomPuts(const char *s)
{
    doomOut(s, (int)strlen(s));
    doomOut("\n", 1);
    return 1;
}

static int doomPutchar(int c)
{
    char ch = (char)c;
    doomOut(&ch, 1);
    return c;
}

static int doomFputs(const char *s, t_DoomFile *f)
{
    (void)f;
    doomOut(s, (int)strlen(s));
    return 1;
}

static t_DoomFile *doomFopen(const char *name, const char *mode)
{
    t_DoomFile *f = NULL;
    for (int i = 0; i < DOOM_FILES; i++)
        if (!doomFiles[i].used)
            f = &doomFiles[i];
    if (f == NULL)
        return NULL;
    memset(f, 0, sizeof(*f));
    doomJobPath(name);
    snprintf(f->name, sizeof(f->name), "%s", doomJob.path);
    if (strchr(mode, 'w') != NULL || strchr(mode, 'a') != NULL)
    {
        const char *dot = strrchr(name, '.');
        if (dot == NULL || strcasecmp(dot, ".dsg") != 0)  // Only saved games: the settings stay as they are.
            return NULL;
        if (doomSaveBuf == NULL)
            doomSaveBuf = doomMalloc(DOOM_SAVE_MAX);
        if (doomSaveBuf == NULL)
            return NULL;
        f->write = true;
        f->buf   = doomSaveBuf;
    }
    else
    {
        doomJob.op = DJ_SIZE;
        if (!doomJobDo())
            return NULL;
        f->size = doomJob.len;
    }
    f->used = true;
    return f;
}

static size_t doomFread(void *buf, size_t size, size_t n, t_DoomFile *f)
{
    if (f == NULL || f->write || size == 0)
        return 0;
    uint32_t len = (uint32_t)(size * n);
    if (f->pos >= f->size)
        return 0;
    if (len > f->size - f->pos)
        len = f->size - f->pos;
    snprintf(doomJob.path, sizeof(doomJob.path), "%s", f->name);
    doomJob.op  = DJ_READ;
    doomJob.at  = f->pos;
    doomJob.len = len;
    doomJob.buf = buf;
    doomJob.got = 0;
    if (!doomJobDo() || doomJob.got <= 0)
        return 0;
    f->pos += (uint32_t)doomJob.got;
    return (size_t)doomJob.got / size;
}

static size_t doomFwrite(const void *buf, size_t size, size_t n, t_DoomFile *f)
{
    if (f == NULL || !f->write)
        return 0;
    uint32_t len = (uint32_t)(size * n);
    if (f->pos + len > DOOM_SAVE_MAX)
        return 0;
    memcpy(f->buf + f->pos, buf, len);
    f->pos += len;
    if (f->pos > f->size)
        f->size = f->pos;
    return n;
}

static int doomFseek(t_DoomFile *f, long at, int whence)
{
    if (f == NULL)
        return -1;
    long to = whence == SEEK_SET ? at : whence == SEEK_CUR ? (long)f->pos + at : (long)f->size + at;
    if (to < 0)
        return -1;
    f->pos = (uint32_t)to;
    return 0;
}

static long doomFtell(t_DoomFile *f)
{
    return f == NULL ? -1 : (long)f->pos;
}

static bool doomWrite(const char *path, uint8_t *buf, uint32_t len)
{
    snprintf(doomJob.path, sizeof(doomJob.path), "%s", path);
    doomJob.op  = DJ_WRITE;
    doomJob.buf = buf;
    doomJob.len = len;
    bool ok = doomJobDo();
    char text[MAX_IC_FILENAME_LEN + 40];
    snprintf(text, sizeof(text), "%s %s, %lu bytes", ok ? "saved" : "could not save", path, (unsigned long)len);
    doomLog(text);
    return ok;
}

static int doomFclose(t_DoomFile *f)
{
    if (f == NULL || !f->used)
        return -1;
    f->used = false;
    if (!f->write)
        return 0;
    const char *slash = strrchr(f->name, '/');
    if (strncasecmp(slash != NULL ? slash + 1 : f->name, "temp", 4) == 0)
    {
        snprintf(doomPending, sizeof(doomPending), "%s", f->name);
        doomPendingLen = f->size;
        return 0;
    }
    return doomWrite(f->name, f->buf, f->size) ? 0 : -1;
}

static int doomRename(const char *from, const char *to)
{
    doomJobPath(from);
    if (doomPending[0] == 0 || strcmp(doomJob.path, doomPending) != 0)
        return -1;
    doomPending[0] = 0;
    doomJobPath(to);
    char path[MAX_IC_FILENAME_LEN];
    snprintf(path, sizeof(path), "%s", doomJob.path);
    return doomWrite(path, doomSaveBuf, doomPendingLen) ? 0 : -1;
}

static int doomRemove(const char *name) { (void)name; return 0; }
static int doomFeof(t_DoomFile *f) { return f == NULL || f->pos >= f->size; }
static int doomFscanf(t_DoomFile *f, const char *fmt, ...) { (void)f; (void)fmt; return EOF; }
static int doomFflush(t_DoomFile *f) { (void)f; return 0; }

// The engine's end: I_Error, I_Quit. Back to the frame, and it stays stopped; quit: back to the menu.
static void *doomJmp[5];
static bool  doomInEngine, doomQuit;

static void doomExit(int code)
{
    doomLine[doomLineLen] = 0;
    if (doomLineLen > 0)
        doomOut("\n", 1);
    if (!doomHalt)
    {
        doomHalt = true;
        doomErr  = code == 0 ? "quit" : doomErrText[0] ? doomErrText : "error";
        doomQuit = code == 0;
        char text[160];
        snprintf(text, sizeof(text), "stopped: %s", doomErr);
        doomLog(text);
    }
    if (doomInEngine)
        __builtin_longjmp(doomJmp, 1);
}

// What the engine is given instead.
#undef  stdout
#undef  stderr
#undef  stdin
#define FILE            t_DoomFile
#define stdout          (&doomStd)
#define stderr          (&doomStd)
#define stdin           (&doomStd)
#define malloc          doomMalloc
#define free            doomFree
#define calloc          doomCalloc
#define realloc         doomRealloc
#define strdup          doomStrdup
#define printf          doomPrintf
#define fprintf         doomFprintf
#define vfprintf        doomVfprintf
#define puts            doomPuts
#define putchar         doomPutchar
#define fputs           doomFputs
#define fopen           doomFopen
#define fclose          doomFclose
#define fread           doomFread
#define fwrite          doomFwrite
#define fseek           doomFseek
#define ftell           doomFtell
#undef  feof                                            // stdio.h's macro.
#define feof            doomFeof
#define fscanf          doomFscanf
#define fflush          doomFflush
#define rename          doomRename
#define remove          doomRemove
#define exit(code)      doomExit(code)
#define abort()         doomExit(-1)
#define getenv(name)    ((char *)NULL)
#define system(cmd)     (-1)
#define mkdir(...)      0
#define DOOM_POLL()     doomPoll()
#ifndef NABU_HOST
#define DOOM_PSRAM      __attribute__((section(".psram.doom")))     // Not in SRAM, which is full.
#endif

#define NABU_DOOM       1
#define FEATURE_SOUND   1                               // Its modules are here: DG_sound_module, DG_music_module.
#define CMAP256         1
#define DOOMGENERIC_RESX DOOM_W
#define DOOMGENERIC_RESY DOOM_H

int DG_ZoneSize(void);

// ---------------------------------------------------------------------------
// The engine
// ---------------------------------------------------------------------------
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wmisleading-indentation"
#pragma GCC diagnostic ignored "-Wparentheses"
#pragma GCC diagnostic ignored "-Wpointer-sign"
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#pragma GCC diagnostic ignored "-Wchar-subscripts"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wformat-truncation"
#pragma GCC diagnostic ignored "-Wformat-overflow"
#pragma GCC diagnostic ignored "-Wstringop-truncation"
#pragma GCC diagnostic ignored "-Wdangling-else"
#pragma GCC diagnostic ignored "-Wempty-body"
#pragma GCC diagnostic ignored "-Wmissing-braces"
#pragma GCC diagnostic ignored "-Wimplicit-function-declaration"
#pragma GCC diagnostic ignored "-Wint-conversion"
#pragma GCC diagnostic ignored "-Wincompatible-pointer-types"
#pragma GCC diagnostic ignored "-Wdiscarded-qualifiers"
#pragma GCC diagnostic ignored "-Wformat"
#pragma GCC diagnostic ignored "-Wunused-value"
#pragma GCC diagnostic ignored "-Wunused-label"
#pragma GCC diagnostic ignored "-Wtype-limits"
#pragma GCC diagnostic ignored "-Wenum-conversion"
#pragma GCC diagnostic ignored "-Warray-bounds"
#pragma GCC diagnostic ignored "-Wstringop-overflow"
#pragma GCC diagnostic ignored "-Wrestrict"
#pragma GCC diagnostic ignored "-Wshift-negative-value"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#pragma GCC diagnostic ignored "-Wcomment"
#pragma GCC diagnostic ignored "-Wpointer-to-int-cast"

#if defined(LoadMenu) && !defined(NAPP_PLUGIN)          // (In a plugin, the DLL's own renaming: obj/nap_doom_names.h.)
#undef LoadMenu                                         // The PC build's Windows headers: m_menu.c has a LoadMenu.
#endif
#ifdef _WIN32
#define DOOM_WIN32
#undef _WIN32                                           // The PC build is as the firmware.
#endif

#include "doom/am_map.c"
#include "doom/doomdef.c"
#include "doom/doomstat.c"
#include "doom/dstrings.c"
#include "doom/d_event.c"
#include "doom/d_items.c"
#include "doom/d_iwad.c"
#include "doom/d_loop.c"
#include "doom/d_main.c"
#include "doom/d_mode.c"
#include "doom/d_net.c"
#include "doom/f_finale.c"
#include "doom/f_wipe.c"
#include "doom/g_game.c"
#include "doom/hu_lib.c"
#include "doom/hu_stuff.c"
#include "doom/info.c"
#include "doom/i_cdmus.c"
#include "doom/i_endoom.c"
#include "doom/i_joystick.c"
#include "doom/i_scale.c"
#include "doom/i_sound.c"
#include "doom/i_system.c"
#include "doom/i_timer.c"
#include "doom/memio.c"
#include "doom/m_argv.c"
#include "doom/m_bbox.c"
#include "doom/m_cheat.c"
#include "doom/m_config.c"
#include "doom/m_controls.c"
#include "doom/m_fixed.c"
#include "doom/m_menu.c"
#include "doom/m_misc.c"
#include "doom/m_random.c"
#include "doom/p_ceilng.c"
#include "doom/p_doors.c"
#include "doom/p_enemy.c"
#include "doom/p_floor.c"
#include "doom/p_inter.c"
#include "doom/p_lights.c"
#include "doom/p_map.c"
#include "doom/p_maputl.c"
#include "doom/p_mobj.c"
#include "doom/p_plats.c"
#include "doom/p_pspr.c"
#include "doom/p_saveg.c"
#include "doom/p_setup.c"
#include "doom/p_sight.c"
#include "doom/p_spec.c"
#include "doom/p_switch.c"
#include "doom/p_telept.c"
#include "doom/p_tick.c"
#include "doom/p_user.c"
#include "doom/r_bsp.c"
#include "doom/r_data.c"
#include "doom/r_draw.c"
#include "doom/r_main.c"
#include "doom/r_plane.c"
#include "doom/r_segs.c"
#include "doom/r_sky.c"
#include "doom/r_things.c"
#include "doom/sha1.c"
#include "doom/sounds.c"
#include "doom/statdump.c"
#include "doom/st_lib.c"
#include "doom/st_stuff.c"
#include "doom/s_sound.c"
#include "doom/tables.c"
#include "doom/v_video.c"
#include "doom/wi_stuff.c"
#include "doom/w_checksum.c"
#include "doom/w_file.c"
#include "doom/w_file_stdc.c"
#include "doom/w_main.c"
#include "doom/w_wad.c"
#include "doom/z_zone.c"
#include "doom/i_input.c"
#include "doom/i_video.c"
#include "doom/dummy.c"

#pragma GCC diagnostic pop
#ifdef DOOM_WIN32
#define _WIN32 1
#endif

#undef printf
#undef fprintf
#undef puts
#undef putchar
#undef fputs
#undef FILE
#undef stdout
#undef stderr
#undef stdin
#undef malloc
#undef free
#undef calloc
#undef realloc
#undef strdup
#undef fopen
#undef fclose
#undef fread
#undef fwrite
#undef fseek
#undef ftell
#undef feof
#undef fscanf
#undef fflush
#undef rename
#undef remove
#undef exit
#undef abort
#undef getenv
#undef system
#undef mkdir
#undef vfprintf

// ---------------------------------------------------------------------------
// Sound, on the AY. The effects (8-bit samples, mostly 11025 a second) are mixed into channel C's volume by an
// interrupt, 8000 times a second (in MAME, every line: 15720). The music (MUS: notes on 16 channels, 140 ticks a second)
// is played by the same interrupt, so that a slow picture does not hold it up: the latest notes as tones on A and B,
// and on C when no effect is playing; the drums (channel 15) as a burst of noise on a channel that is free.
// ---------------------------------------------------------------------------
#define DOOM_SFX_CH     8
#define DOOM_AY_CLOCK   1789773                         // 3.579545 MHz / 2.
#define DOOM_MUS_RATE   140
#ifndef NABU_HOST
#define DOOM_SND_ALARM  2                               // Timer 1's alarm 1 is SCI's and Another World's.
#define DOOM_SND_RATE   8000
#else
#define DOOM_SND_RATE   15720                           // A line.
#endif

typedef struct
{
    const uint8_t *data;                                // Unsigned 8-bit.
    uint32_t       len, pos, inc;                       // pos, inc: 16.16.
    uint8_t        vol;                                 // 0-127.
} t_DoomSfx;
typedef struct
{
    uint8_t  note, vel, vol;
    bool     on;
    uint32_t when;
} t_DoomMusCh;

static t_DoomSfx      doomSfx[DOOM_SFX_CH];
static uint8_t        doomLvl[256];                     // A level 0-255 as the AY's (3 dB a step).
static uint16_t       doomPeriod[128];                  // A note's tone period.
static volatile bool  doomSndOn;
static bool           doomPcm, doomPcmWas;              // Effects are playing: C is theirs.
static uint8_t        doomAyReg[16];
static uint16_t       doomAyKnown;
static const uint8_t *doomMusStart, *doomMusEnd, *doomMusAt;
static volatile bool  doomMusPlaying;
static bool           doomMusLoop, doomMusPaused;
static uint32_t       doomMusDelay, doomMusTicks, doomMusAcc;
static uint8_t        doomMusVol = 100;
static t_DoomMusCh    doomMusCh[16];
static int8_t         doomVoice[3] = { -1, -1, -1 };    // The MUS channel each of A B C plays.
static uint8_t        doomDrumLeft, doomDrumNoise, doomDrumLevel;
#ifndef NABU_HOST
static bool           doomSndIrq;
#endif

static DOOM_HOT void doomAy(uint8_t r, uint8_t v)
{
    if ((doomAyKnown >> r) & 1 && doomAyReg[r] == v)
        return;
    doomAyReg[r]  = v;
    doomAyKnown  |= (uint16_t)(1u << r);
    Z80CPU_writePhysicalIO(doomCpu, NABU_IO_PSG_ADDR, r);
    Z80CPU_writePhysicalIO(doomCpu, NABU_IO_PSG_DATA, v);
}

static DOOM_HOT void doomMusAllOff(void)
{
    for (int c = 0; c < 16; c++)
        doomMusCh[c].on = false;
    doomDrumLeft = 0;
}

// The channels that play: the latest notes, each on the channel it had if it can.
static DOOM_HOT void doomMusVoices(void)
{
    int     n = doomPcm ? 2 : 3, pick[3], np = 0;
    uint8_t mixer = 0x3F, level[3] = { 0, 0, 0 };
    for (int k = 0; k < n; k++)
    {
        int best = -1;
        for (int c = 0; c < 15; c++)
        {
            bool had = false;
            for (int j = 0; j < np; j++)
                had |= pick[j] == c;
            if (doomMusCh[c].on && !had && (best < 0 || doomMusCh[c].when > doomMusCh[best].when))
                best = c;
        }
        if (best < 0)
            break;
        pick[np++] = best;
    }
    int8_t slot[3] = { -1, -1, -1 };
    for (int v = 0; v < n; v++)
        for (int j = 0; j < np; j++)
            if (pick[j] >= 0 && pick[j] == doomVoice[v])
            {
                slot[v] = (int8_t)pick[j];
                pick[j] = -1;
            }
    for (int j = 0; j < np; j++)
        for (int v = 0; v < n && pick[j] >= 0; v++)
            if (slot[v] < 0)
            {
                slot[v] = (int8_t)pick[j];
                pick[j] = -1;
            }
    for (int v = 0; v < 3; v++)
    {
        doomVoice[v] = v < n ? slot[v] : -1;
        if (doomVoice[v] < 0)
            continue;
        t_DoomMusCh *m = &doomMusCh[doomVoice[v]];
        uint16_t     p = doomPeriod[m->note];
        uint32_t     l = (uint32_t)m->vel * m->vol * doomMusVol / 8001;     // 127 * 127 * 127 / 255
        doomAy((uint8_t)(v * 2), (uint8_t)p);
        doomAy((uint8_t)(v * 2 + 1), (uint8_t)(p >> 8));
        level[v] = doomLvl[l > 255 ? 255 : l];
        mixer   &= (uint8_t)~(1u << v);
    }
    if (doomDrumLeft > 0)
    {
        for (int v = 0; v < n; v++)
            if (doomVoice[v] < 0)
            {
                doomAy(6, doomDrumNoise);
                mixer   &= (uint8_t)~(8u << v);
                level[v] = doomDrumLevel;
                break;
            }
        doomDrumLeft--;
        doomDrumLevel = doomDrumLevel > 1 ? (uint8_t)(doomDrumLevel - 1) : 0;
    }
    if (doomPcm)
        mixer |= 0x24;                                  // C: the effects'.
    doomAy(7, (uint8_t)(0x40 | mixer));                 // The NABU's directions: A out, B in.
    for (int v = 0; v < n; v++)
        doomAy((uint8_t)(8 + v), level[v]);
}

static DOOM_HOT void doomMusDrum(uint8_t note)
{
    uint32_t l = (uint32_t)doomMusCh[15].vel * doomMusCh[15].vol * doomMusVol / 8001;
    doomDrumLevel = doomLvl[l > 255 ? 255 : l];
    if (note == 42 || note == 44 || note == 46 || note == 51 || note == 53 || note == 59)     // Hi-hats, rides.
    {
        doomDrumNoise = 1;
        doomDrumLeft  = 3;
    }
    else if (note <= 36)                                // Bass drums.
    {
        doomDrumNoise = 31;
        doomDrumLeft  = 8;
    }
    else
    {
        doomDrumNoise = 10;
        doomDrumLeft  = 6;
    }
}

// A tick of the score: its events, up to the next delay.
static DOOM_HOT void doomMusTick(void)
{
    doomMusTicks++;
    if (!doomMusPlaying || doomMusPaused)
        return;
    if (doomMusDelay > 0 && --doomMusDelay > 0)
        return;
    for (int guard = 0; guard < 256; guard++)
    {
        if (doomMusAt >= doomMusEnd)
        {
            if (!doomMusLoop)
            {
                doomMusPlaying = false;
                doomMusAllOff();
                return;
            }
            doomMusAt = doomMusStart;
            doomMusAllOff();
            return;
        }
        uint8_t ev = *doomMusAt++, c = ev & 15, b;
        switch ((ev >> 4) & 7)
        {
        case 0:                                         // Release a note.
            b = *doomMusAt++ & 127;
            if (doomMusCh[c].note == b)
                doomMusCh[c].on = false;
            break;
        case 1:                                         // Play a note.
            b = *doomMusAt++;
            if (b & 0x80)
                doomMusCh[c].vel = *doomMusAt++ & 127;
            doomMusCh[c].note = b & 127;
            doomMusCh[c].on   = c != 15;
            doomMusCh[c].when = doomMusTicks;
            if (c == 15)
                doomMusDrum(b & 127);
            break;
        case 2:                                         // Pitch wheel.
            doomMusAt++;
            break;
        case 3:                                         // System: 10 and 11 stop the channel's notes.
            b = *doomMusAt++;
            if (b == 10 || b == 11)
                doomMusCh[c].on = false;
            break;
        case 4:                                         // Controller: 3 is the volume.
            b = *doomMusAt++;
            if (b == 3)
                doomMusCh[c].vol = *doomMusAt & 127;
            doomMusAt++;
            break;
        case 5:                                         // End of a measure.
            break;
        default:                                        // The end.
            doomMusAt = doomMusEnd;
            continue;
        }
        if (ev & 0x80)
        {
            uint32_t d = 0;
            do
            {
                b = *doomMusAt++;
                d = d * 128 + (b & 127);
            } while ((b & 0x80) && doomMusAt < doomMusEnd);
            if (d > 0)
            {
                doomMusDelay = d;
                return;
            }
        }
    }
}

// A sample: the music if a tick is due, and the effects.
static DOOM_HOT void doomSndTick(void)
{
    doomMusAcc += DOOM_MUS_RATE;
    if (doomMusAcc >= DOOM_SND_RATE)
    {
        doomMusAcc -= DOOM_SND_RATE;
        doomMusTick();
        doomMusVoices();
    }
    if (!doomPcm)
        return;
    int  s   = 0;
    bool any = false;
    for (int c = 0; c < DOOM_SFX_CH; c++)
    {
        t_DoomSfx *ch = &doomSfx[c];
        if (ch->data == NULL)
            continue;
        uint32_t p = ch->pos >> 16;
        if (p >= ch->len)
        {
            ch->data = NULL;
            continue;
        }
        s += ((int)ch->data[p] - 128) * ch->vol / 127;
        ch->pos += ch->inc;
        any = true;
    }
    if (!any)
    {
        doomPcm = false;
        doomAy(10, 0);
        doomMusVoices();
        return;
    }
    s += 128;
    uint8_t l = doomLvl[s < 0 ? 0 : s > 255 ? 255 : s];
    doomAyReg[10] = l;                                  // Every sample: no need to look.
    Z80CPU_writePhysicalIO(doomCpu, NABU_IO_PSG_ADDR, 10);
    Z80CPU_writePhysicalIO(doomCpu, NABU_IO_PSG_DATA, l);
}

#ifndef NABU_HOST
static void __func_in_RAM(doomSndIsr)(void)
{
    static uint32_t next;
    timer1_hw->intr = 1u << DOOM_SND_ALARM;
    if (!doomSndOn)
        return;
    doomSndTick();
    next = (next == 0 ? timer1_hw->timerawl : next) + 1000000 / DOOM_SND_RATE;
    if ((int32_t)(next - timer1_hw->timerawl) < 3)      // Late (a long transfer): on from now.
        next = timer1_hw->timerawl + 3;
    timer1_hw->alarm[DOOM_SND_ALARM] = next;
}
#endif

// From the first frame, on Core 1: its interrupt is Core 1's.
static void doomSndStart(void)
{
    float th = 255.0f * 0.8408964f;                     // A level l is from 255 * 2^((l - 15.5) / 2): 3 dB a step.
    int   l  = 15;
    for (int i = 255; i >= 0; i--)
    {
        while (l > 0 && (float)i < th)
        {
            l--;
            th *= 0.70710678f;
        }
        doomLvl[i] = (uint8_t)(i == 0 ? 0 : l);
    }
    float f = 8.1757989f;                               // Note 0; a semitone is 2^(1/12).
    for (int n = 0; n < 128; n++, f *= 1.0594631f)
    {
        int p = (int)((float)DOOM_AY_CLOCK / (16.0f * f) + 0.5f);
        doomPeriod[n] = (uint16_t)(p < 1 ? 1 : p > 4095 ? 4095 : p);
    }
    memset(doomSfx, 0, sizeof(doomSfx));
    memset(doomMusCh, 0, sizeof(doomMusCh));
    for (int c = 0; c < 16; c++)
        doomMusCh[c].vol = 100;
    doomVoice[0] = doomVoice[1] = doomVoice[2] = -1;
    doomPcm = doomPcmWas = false;
    doomMusPlaying = false;
    doomMusAcc = doomMusTicks = doomMusDelay = 0;
    doomDrumLeft = 0;
    doomAyKnown = 0;
    for (int r = 0; r < 11; r++)
        NabuConsole_PsgForget((uint8_t)r);              // They are written here, not through the console.
    doomAy(8, 0);
    doomAy(9, 0);
    doomAy(10, 0);
    doomSndOn = true;
#ifndef NABU_HOST
    if (!doomSndIrq)
    {
        irq_set_exclusive_handler(TIMER1_IRQ_2, doomSndIsr);
        irq_set_enabled(TIMER1_IRQ_2, true);
        doomSndIrq = true;
    }
    hw_set_bits(&timer1_hw->inte, 1u << DOOM_SND_ALARM);
    timer1_hw->alarm[DOOM_SND_ALARM] = timer1_hw->timerawl + 50;
#endif
}

static void doomSndStop(void)
{
    doomSndOn = false;
#ifndef NABU_HOST
    hw_clear_bits(&timer1_hw->inte, 1u << DOOM_SND_ALARM);     // No more of its interrupts: its code may go.
    timer1_hw->intr = 1u << DOOM_SND_ALARM;
#endif
    if (doomCpu != NULL)
    {
        Z80CPU_writePhysicalIO(doomCpu, NABU_IO_PSG_ADDR, 7);
        Z80CPU_writePhysicalIO(doomCpu, NABU_IO_PSG_DATA, 0x7F);
        for (int r = 8; r < 11; r++)
        {
            Z80CPU_writePhysicalIO(doomCpu, NABU_IO_PSG_ADDR, (uint8_t)r);
            Z80CPU_writePhysicalIO(doomCpu, NABU_IO_PSG_DATA, 0);
        }
        for (int r = 0; r < 11; r++)
            NabuConsole_PsgForget((uint8_t)r);
    }
}

static inline uint32_t doomIrqOff(void)
{
#ifndef NABU_HOST
    return save_and_disable_interrupts();
#else
    return 0;
#endif
}

static inline void doomIrqOn(uint32_t irq)
{
#ifndef NABU_HOST
    restore_interrupts(irq);
#else
    (void)irq;
#endif
}

// The engine's sound module.
static snddevice_t doomSndDevices[] = { SNDDEVICE_SB, SNDDEVICE_PAS, SNDDEVICE_GUS, SNDDEVICE_WAVEBLASTER, SNDDEVICE_SOUNDCANVAS, SNDDEVICE_AWE32 };
static boolean     doomSfxPrefix;

static boolean doomSfxInit(boolean use_sfx_prefix)
{
    doomSfxPrefix = use_sfx_prefix;
    return true;
}

static void doomSfxShutdown(void)
{
    uint32_t irq = doomIrqOff();
    for (int c = 0; c < DOOM_SFX_CH; c++)
        doomSfx[c].data = NULL;
    doomIrqOn(irq);
}

static int doomSfxLump(sfxinfo_t *sfx)
{
    char name[9];
    if (sfx->link != NULL)
        sfx = sfx->link;
    snprintf(name, sizeof(name), doomSfxPrefix ? "ds%s" : "%s", DEH_String(sfx->name));
    return W_CheckNumForName(name);
}

static void doomSfxUpdate(void)
{
}

static void doomSfxParams(int c, int vol, int sep)
{
    (void)sep;
    if (c >= 0 && c < DOOM_SFX_CH)
        doomSfx[c].vol = (uint8_t)(vol < 0 ? 0 : vol > 127 ? 127 : vol);
}

static int doomSfxStart(sfxinfo_t *sfx, int c, int vol, int sep)
{
    (void)sep;
    if (c < 0 || c >= DOOM_SFX_CH || sfx->lumpnum < 0)
        return -1;
    int            len  = W_LumpLength(sfx->lumpnum);
    const uint8_t *d    = W_CacheLumpNum(sfx->lumpnum, PU_STATIC);     // Kept: the interrupt reads it.
    if (len < 8 || d[0] != 3 || d[1] != 0)
        return -1;
    uint32_t rate = (uint32_t)(d[2] | (d[3] << 8)), n = (uint32_t)(d[4] | (d[5] << 8) | (d[6] << 16) | ((uint32_t)d[7] << 24));
    if (n > (uint32_t)len - 8 || n <= 48 || rate == 0)
        return -1;
    uint32_t irq = doomIrqOff();
    t_DoomSfx *ch = &doomSfx[c];
    ch->data = d + 8 + 16;                              // Padding of 16 at both ends, as Chocolate Doom leaves out.
    ch->len  = n - 32;
    ch->pos  = 0;
    ch->inc  = (uint32_t)(((uint64_t)rate << 16) / DOOM_SND_RATE);
    ch->vol  = (uint8_t)(vol < 0 ? 0 : vol > 127 ? 127 : vol);
    if (!doomPcm)
    {
        doomPcm = true;
        doomMusVoices();                                // C is the effects' from now.
    }
    doomIrqOn(irq);
    return c;
}

static void doomSfxStop(int c)
{
    if (c < 0 || c >= DOOM_SFX_CH)
        return;
    uint32_t irq = doomIrqOff();
    doomSfx[c].data = NULL;
    doomIrqOn(irq);
}

static boolean doomSfxPlaying(int c)
{
    return c >= 0 && c < DOOM_SFX_CH && doomSfx[c].data != NULL;
}

static void doomSfxCache(sfxinfo_t *sounds, int num)
{
    (void)sounds;
    (void)num;
}

sound_module_t DG_sound_module =
{
    doomSndDevices, sizeof(doomSndDevices) / sizeof(doomSndDevices[0]),
    doomSfxInit, doomSfxShutdown, doomSfxLump, doomSfxUpdate, doomSfxParams, doomSfxStart, doomSfxStop, doomSfxPlaying, doomSfxCache,
};

// The engine's music module: MUS only.
static boolean doomMusInit(void)
{
    return true;
}

static void doomMusShutdown(void)
{
    doomMusPlaying = false;
}

static void doomMusSetVolume(int v)
{
    doomMusVol = (uint8_t)(v < 0 ? 0 : v > 127 ? 127 : v);
}

static void doomMusPause(void)
{
    doomMusPaused = true;
}

static void doomMusResume(void)
{
    doomMusPaused = false;
}

static void *doomMusRegister(void *data, int len)
{
    const uint8_t *d = data;
    if (len < 16 || memcmp(d, "MUS\x1a", 4) != 0)
        return NULL;
    int n = d[4] | (d[5] << 8), at = d[6] | (d[7] << 8);
    if (at >= len)
        return NULL;
    if (n > len - at)
        n = len - at;
    uint32_t irq = doomIrqOff();
    doomMusPlaying = false;
    doomMusStart   = d + at;
    doomMusEnd     = d + at + n;
    doomMusAt      = doomMusStart;
    doomIrqOn(irq);
    return (void *)doomMusStart;
}

static void doomMusUnregister(void *handle)
{
    if (handle != NULL && handle == (void *)doomMusStart)
    {
        uint32_t irq = doomIrqOff();
        doomMusPlaying = false;
        doomMusAllOff();
        doomMusStart = doomMusEnd = doomMusAt = NULL;
        doomIrqOn(irq);
    }
}

static void doomMusPlay(void *handle, boolean looping)
{
    if (handle == NULL || handle != (void *)doomMusStart)
        return;
    uint32_t irq = doomIrqOff();
    doomMusAt     = doomMusStart;
    doomMusDelay  = 0;
    doomMusLoop   = looping;
    doomMusPaused = false;
    doomMusAllOff();
    for (int c = 0; c < 16; c++)
    {
        doomMusCh[c].vol = 100;
        doomMusCh[c].vel = 100;
    }
    doomMusPlaying = true;
    doomIrqOn(irq);
}

static void doomMusStop(void)
{
    uint32_t irq = doomIrqOff();
    doomMusPlaying = false;
    doomMusAllOff();
    doomIrqOn(irq);
}

static boolean doomMusIsPlaying(void)
{
    return doomMusPlaying;
}

static void doomMusPoll(void)
{
}

music_module_t DG_music_module =
{
    doomSndDevices, sizeof(doomSndDevices) / sizeof(doomSndDevices[0]),
    doomMusInit, doomMusShutdown, doomMusSetVolume, doomMusPause, doomMusResume, doomMusRegister, doomMusUnregister,
    doomMusPlay, doomMusStop, doomMusIsPlaying, doomMusPoll,
};

// What the engine's settings name, with no SDL here.
int   use_libsamplerate   = 0;
float libsamplerate_scale = 0.65f;
char *timidity_cfg_path   = "";

void I_InitTimidityConfig(void)
{
}

// ---------------------------------------------------------------------------
// What doomgeneric asks of a port
// ---------------------------------------------------------------------------
pixel_t *DG_ScreenBuffer = NULL;                        // Not used: I_FinishUpdate calls DG_DrawFrame straight away.

void DG_Init(void)
{
}

void DG_SetWindowTitle(const char *title)
{
    (void)title;
}

uint32_t DG_GetTicksMs(void)
{
#ifdef NABU_HOST
    return (uint32_t)((uint64_t)doomFrames * 1000 / 60) + doomSleptMs;       // The frames: it is the same every time.
#else
    return (uint32_t)((time_us_64() - doomT0) / 1000);
#endif
}

void DG_SleepMs(uint32_t ms)
{
#ifdef NABU_HOST
    doomSleptMs += ms;
#else
    uint64_t until = time_us_64() + (uint64_t)ms * 1000;
    while (time_us_64() < until)
        doomPoll();
#endif
}

// The intermission's background, as WI_slamBackground drew it: what differs from it (the text, the map's marks) is kept
// (picKeep): those tiles have names first, and if there are too few, tiles of the background take the nearest pattern.
static uint8_t *doomBg;                                 // DOOM_W x DOOM_H, from the heap.
static bool     doomBgNew;

void DG_Backdrop(void)
{
    if (doomBg == NULL)
        return;
    memcpy(doomBg, I_VideoBuffer, DOOM_W * DOOM_H);
    doomBgNew = true;
}

static void doomKeepTiles(const uint8_t *s)
{
    picKeepOn = doomBgNew && gamestate == GS_INTERMISSION;
    doomBgNew = false;
    if (!picKeepOn)
        return;
    memset(picKeep, 0, sizeof(picKeep));
    for (int y = 0; y < DOOM_H; y++)                    // A tile is 10 x 8 here.
    {
        const uint8_t *a = s + y * DOOM_W, *b = doomBg + y * DOOM_W;
        uint32_t      *k = &picKeep[(DOOM_TOP + y) >> 3];
        for (int x = 0; x < DOOM_W; x++)
            if (a[x] != b[x])
                *k |= 1u << (x / 10);
    }
}

// Not the game's view: a new screen's palettes, and text's columns (in the flash: it need not be fast).
static bool __attribute__((noinline)) doomDrawOther(const uint8_t *s)
{
    static int state = -1, redesign;                    // Another screen (the intermission's red text, the title):
    if ((int)gamestate != state)                        // palettes for it, now and when it has settled.
    {
        state    = (int)gamestate;
        redesign = 8;
    }
    if (redesign > 0 && (--redesign == 7 || redesign == 0))
    {
        picDesign = true;
        picWait   = 0;
    }
    doomKeepTiles(s);
    if (gamestate != GS_LEVEL)                          // Text (the intermission, the menus): of every five columns,
    {                                                   // the one most like the next is left out, not a thin stroke.
        uint8_t drop[DOOM_W / 5];
        for (int g = 0; g < DOOM_W / 5; g++)
        {
            int same[5] = {0};
            for (int y = 0; y < DOOM_H; y++)
            {
                const uint8_t *r = s + y * DOOM_W + g * 5;
                for (int i = 0; i < 4; i++)
                    same[i] += r[i] == r[i + 1];
                same[4] += g + 1 < DOOM_W / 5 ? r[4] == r[5] : DOOM_H;
            }
            int best = 4;
            for (int i = 0; i < 4; i++)
                if (same[i] > same[best])
                    best = i;
            drop[g] = (uint8_t)best;
        }
        for (int y = 0; y < DOOM_H; y++, s += DOOM_W)
        {
            uint8_t *d = picBuf[DOOM_TOP + y];
            for (int g = 0; g < DOOM_W / 5; g++)
                for (int i = 0; i < 5; i++)
                    if (i != drop[g])
                        *d++ = s[g * 5 + i];
        }
        return true;
    }
    return false;
}

// The picture: 320 columns to 256, the fifth of every five left out. 200 lines in the middle of 240.
void DOOM_HOT DG_DrawFrame(void)
{
    if (palette_changed)
    {
        for (int i = 0; i < 256; i++)
            picRgb[i] = (uint16_t)(((colors[i].r >> 4) << 8) | ((colors[i].g >> 4) << 4) | (colors[i].b >> 4));
        picRgbNew       = true;
        palette_changed = false;
    }
    const uint8_t *s = I_VideoBuffer;
    if (s == NULL)
        return;
    if (doomDrawOther(s))
    {
        doomDrawn++;
        return;
    }
    for (int y = 0; y < DOOM_H; y++)
    {
        uint8_t *d = picBuf[DOOM_TOP + y];
        for (int x = 0; x < DOOM_W / 5; x++)
        {
            d[0] = s[0];
            d[1] = s[1];
            d[2] = s[2];
            d[3] = s[3];
            d += 4;
            s += 5;
        }
    }
    doomDrawn++;
}

// ---------------------------------------------------------------------------
// The keyboard and the joysticks, as the engine's keys: presses and releases.
// ---------------------------------------------------------------------------
static uint16_t doomQ[DOOM_KEYS];                       // Bit 8: pressed.
static uint8_t  doomQIn, doomQOut;
static uint8_t  doomStickSel, doomStick[2];
static bool     doomRun;
static struct { uint8_t key; uint32_t until; } doomHeld[8];

static void doomPost(uint8_t key, bool down)
{
    if ((uint8_t)(doomQIn - doomQOut) < DOOM_KEYS)
        doomQ[doomQIn++ % DOOM_KEYS] = (uint16_t)(key | (down ? 0x100 : 0));
}

// A key with no release from the keyboard: down now, up when no byte of it has come for a while (it repeats).
static void doomTap(uint8_t key)
{
    uint32_t now = DG_GetTicksMs();
    int      free = -1;
    for (int i = 0; i < 8; i++)
    {
        if (doomHeld[i].key == key)
        {
            doomHeld[i].until = now + DOOM_HOLD_MS;
            return;
        }
        if (doomHeld[i].key == 0)
            free = i;
    }
    doomPost(key, true);
    if (free < 0)
    {
        doomPost(key, false);
        return;
    }
    doomHeld[free].key   = key;
    doomHeld[free].until = now + DOOM_HOLD_MS;
}

// NABU joystick bits 0-4: left, down, right, up, fire. The first moves and fires; the second steps aside and opens.
static void doomStickTo(int n, uint8_t s)
{
    static const uint8_t keys[2][5] = { { KEY_LEFTARROW, KEY_DOWNARROW, KEY_RIGHTARROW, KEY_UPARROW, KEY_FIRE },
                                        { KEY_STRAFE_L, KEY_DOWNARROW, KEY_STRAFE_R, KEY_UPARROW, KEY_USE } };
    uint8_t was = doomStick[n];
    for (int i = 0; i < 5; i++)
    {
        if (((was ^ s) >> i) & 1)
            doomPost(keys[n][i], (s >> i) & 1);
    }
    doomStick[n] = s;
}

static void doomKeys(void)
{
    static const uint8_t special[8] = { KEY_RIGHTARROW, KEY_LEFTARROW, KEY_UPARROW, KEY_DOWNARROW, KEY_STRAFE_R, KEY_STRAFE_L, KEY_FIRE, KEY_USE };
    for (;;)
    {
        int b = NabuConsole_Key();
        if (b < 0)
            break;
        if (b >= 0x80 && b < 0x84)
            doomStickSel = (uint8_t)(b & 3);
        else if (b >= 0xA0 && b < 0xC0)
        {
            if (doomStickSel <= 1)
                doomStickTo(doomStickSel, (uint8_t)(b & 0x1F));
        }
        else if (b >= 0xE0 && b <= 0xE7)                // Right left up down >>> <<< NO YES
            doomPost(special[b - 0xE0], true);
        else if (b >= 0xF0 && b <= 0xF7)
            doomPost(special[b - 0xF0], false);
        else if (b == 0xE8)                             // SYM: run, or stop.
        {
            doomRun = !doomRun;
            doomPost(KEY_RSHIFT, doomRun);
        }
        else if (b == 0xE9)                             // PAUSE
            doomTap(KEY_PAUSE);
        else if (b == 0xEA || b == 0x1B)                // TV/NABU, ESC
            doomTap(KEY_ESCAPE);
        else if (b == '\r' || b == '\n')
            doomTap(KEY_ENTER);
        else if (b == '\t')
            doomTap(KEY_TAB);
        else if (b == ' ')
            doomTap(KEY_USE);
        else if (b == 0x7F || b == 8)
            doomTap(KEY_BACKSPACE);
        else if (b > ' ' && b < 0x7F)
            doomTap((uint8_t)tolower(b));
    }
    uint32_t now = DG_GetTicksMs();
    for (int i = 0; i < 8; i++)
    {
        if (doomHeld[i].key != 0 && (int32_t)(now - doomHeld[i].until) >= 0)
        {
            doomPost(doomHeld[i].key, false);
            doomHeld[i].key = 0;
        }
    }
}

int DG_GetKey(int *pressed, unsigned char *key)
{
    if (doomQIn == doomQOut)
        return 0;
    uint16_t k = doomQ[doomQOut++ % DOOM_KEYS];
    *pressed = (k & 0x100) != 0;
    *key     = (unsigned char)k;
    return 1;
}

// ---------------------------------------------------------------------------
// The frame
// ---------------------------------------------------------------------------
static char *doomArgv[4];

static void doomFrame(void)
{
    doomFrames++;
    if (doomHalt)
        return;
    doomKeys();
    if (doomBegin)
    {
        doomBegin = false;
        doomArgv[0] = "doom";
        doomArgv[1] = "-iwad";
        doomArgv[2] = doomPath;
        doomArgv[3] = NULL;
        memset(ticdata, 0, sizeof(ticdata));            // The tables in the PSRAM (DOOM_PSRAM): no one cleared them.
        memset(intercepts, 0, sizeof(intercepts));
        memset(itemrespawnque, 0, sizeof(itemrespawnque));
        memset(drawsegs, 0, sizeof(drawsegs));
        memset(viewangletox, 0, sizeof(viewangletox));
        memset(captured_stats, 0, sizeof(captured_stats));
        memcpy(states, states_init, sizeof(states));
        memcpy(mobjinfo, mobjinfo_init, sizeof(mobjinfo));
        doomInEngine = true;
        if (__builtin_setjmp(doomJmp) == 0)
        {
            myargc = 3;
            myargv = doomArgv;
            M_FindResponseFile();
            DG_Init();
            doomBg = doomMalloc(DOOM_W * DOOM_H);
            doomSndStart();
            D_DoomMain();                               // Ends with the first tic.
            doomStarted = true;
            doomTics    = (uint32_t)I_GetTime();
        }
        doomInEngine = false;
        return;
    }
#ifdef NABU_HOST
    static int exitAt = -1;                             // DOOMEXIT=<frame>: the level ends then (a test).
    if (exitAt < 0)
        exitAt = getenv("DOOMEXIT") ? atoi(getenv("DOOMEXIT")) : 0;
    if (doomStarted && exitAt > 0 && doomFrames == (uint32_t)exitAt && gamestate == GS_LEVEL)
        G_ExitLevel();
#endif
    if (!doomStarted || (uint32_t)I_GetTime() == doomTics)      // A tic is due: else the engine would wait for one.
        return;
    doomInEngine = true;
    if (__builtin_setjmp(doomJmp) == 0)
        doomgeneric_Tick();
    doomInEngine = false;
    doomTics = (uint32_t)I_GetTime();
    if (doomHalt && doomQuit)                           // Quit Game, Y: back to the SD card's browser.
    {
        doomQuit = false;
        NabuMenu_Return(doomCpu);
    }
}

void DOOM_HOT NabuDoom_Line(t_Z80CPU *cpu)
{
    if (!doomOn)
        return;
#ifdef NABU_HOST
    if (doomSndOn)
        doomSndTick();                                  // A line: the sound's sample.
#endif
    if (!picStep(cpu))
        return;
    PIC_LINE(cpu);
    if (picY == 0)
        doomFrame();
    if (picY == 240)
    {
        if (PIC_DUE())
            PIC_SHOW(cpu);
#ifdef NABU_HOST
        NabuHost_DoomFrame();
#endif
    }
}

#ifndef NABU_HOST
void DOOM_HOT NabuDoom_Run(t_Z80CPU *cpu)
{
    NabuDoom_Line(cpu);
    picPace();
}
#endif

void NabuDoom_Start(t_Z80CPU *cpu, const char *path)
{
#ifdef NABU_HOST
    NabuHost_DoomReset();                               // The engine as new: a plugin is, each time it is loaded.
#endif
    doomCpu = cpu;
    snprintf(doomPath, sizeof(doomPath), "%s", path);              // Before the PSRAM it is in is used.
    snprintf(doomFolder, sizeof(doomFolder), "%s", path);
    char *slash = strrchr(doomFolder, '/');
    if (slash != NULL)
        *slash = 0;
    else
        doomFolder[0] = 0;
    doomHeap    = NDOOM_MEM(cpu);
    doomHeapTop = doomHeap;
    doomHeapEnd = doomHeap + (size_t)NDOOM_BANKS * MEMORY_PAGE_SIZE;
    doomSaveBuf = NULL;
    doomPending[0] = 0;
    doomLineLen = 0;
    memset(doomFiles, 0, sizeof(doomFiles));
    doomQIn = doomQOut = 0;
    doomStickSel = 0;
    doomStick[0] = doomStick[1] = 0;
    doomRun = false;
    memset(doomHeld, 0, sizeof(doomHeld));
    doomFrames  = 0;
    doomDrawn   = 0;
    doomHalt    = false;
    doomQuit    = false;
    doomErr     = NULL;
    doomErrText[0] = 0;
    doomStarted = false;
    doomInEngine = false;
#ifdef NABU_HOST
    doomSleptMs = 0;
#else
    doomT0 = time_us_64();
#endif

    memset(picRgb, 0, sizeof(picRgb));
    picRgbNew = true;
    memset(picBuf, 0, sizeof(picBuf));
    PIC_BEGIN();
    picTimeStart();
    picStart(cpu);
#ifdef PIC_TMS
    picTmsTop = DOOM_TOP;                                    // A TMS9918A's 192 lines.
    picTmsH   = DOOM_H;
#endif
    for (int y = 0; y < PIC_LINES; y++)
        picLine[y].on = true;
    picBorder = 0;

    doomBegin  = true;
    doomOn     = true;
    f18Restore = true;
}

void NabuDoom_Stop(t_Z80CPU *cpu)
{
    (void)cpu;
    doomOn = false;
    doomSndStop();
}
