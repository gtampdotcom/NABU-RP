/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuAgi.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - Sierra's AGI games (version 2), with an F18A or a PICO9918 and the AY
//
//                  The interpreter is NabuAgi.inl. The game is a .zip with its files (LOGDIR, PICDIR,
//                  VIEWDIR, SNDDIR, OBJECT, WORDS.TOK, VOL.*), unpacked when it starts, or the LOGDIR of a
//                  folder with them, which the menu reads. The picture is shown as NabuPic.inl shows any
//                  other, the PCjr's voices are the AY's.
//
//                  Keys: the NABU's are the PC's. The arrows and the joystick walk, its button is ENTER.
//                  YES is ENTER, NO is ESC. SYM and then 1-9, 0 are F1-F10. >>> and <<< make the game
//                  faster and slower (Slow, Normal, Fast, Fastest, as its Speed menu).
//
//                  Saved games: ten, NABUAGI.0-9 in the game's folder (a zip's: its name, .0-9).
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifdef NAPP_PLUGIN                                     // Built into a .nap (napp/agi): napp_fw.h is the firmware.
#include "napp_fw.h"
#include "drivers/NABU/NabuAgi.h"
#else
#include "Z80CPU.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <stdlib.h>
#include <pico/stdlib.h>
#include "intercore.h"
#include "ESP.h"
#include "drivers/NABU/NabuPC.h"
#ifdef NABU_HOST
void NabuHost_Core0(void);
#endif
#include "drivers/NABU/NabuConsole.h"
#include "drivers/NABU/NabuF18A.h"
#include "drivers/NABU/NabuAgi.h"
#include "drivers/NABU/NabuMenu.h"
#endif

#ifndef NABU_HOST
#define AGI_HOT         __attribute__((section(".time_critical.agi")))
#else
#define AGI_HOT
#endif
#define ZIP_HOT         AGI_HOT

#define PIC_COLOURS     16
#define PIC_PIX         uint8_t
#ifdef NFW_QUEUE
#define PIC_DEFER                                       // What is seen changes in the blank (NabuPic.inl picCommit, picOut).
#define PIC_OUT
#endif
#include "NabuPic.inl"
#include "NabuZip.inl"
static t_Z80CPU  *agiCpu;
static bool       agiGone;                 // Quit: back to the menu, nothing more is run.
static void       agiQuit(void);
#include "NabuAgi.inl"

static bool       agiOn, agiSym;
static uint8_t    agiStick, agiFire;
static t_Z80CPU  *agiCpu;
static const uint8_t *agiZip;                           // While it is unpacked.
static uint32_t   agiZipSize, agiZipAt;

// ---------------------------------------------------------------------------
// The files. These are in flash and use no variables.
// ---------------------------------------------------------------------------
const char *NabuAgi_Name(int i, char *buf)
{
    static const char *const name[6] = { "LOGDIR", "PICDIR", "VIEWDIR", "SNDDIR", "OBJECT", "WORDS.TOK" };
    if (i < 6)
        strcpy(buf, name[i]);
    else
        snprintf(buf, 12, "VOL.%d", i - 6);
    return buf;
}

int NabuAgi_File(const char *name)
{
    char buf[12];
    const char *slash = strrchr(name, '/');
    if (slash != NULL)
        name = slash + 1;
    for (int i = 0; i < NAGI_COUNT; i++)
    {
        if (strcasecmp(name, NabuAgi_Name(i, buf)) == 0)
            return i;
    }
    // AGI v3: <game>DIR (as LOGDIR) and <game>VOL.n, <game> of 1 to 5 letters or digits.
    int n = (int)strlen(name), p = 0;
    while (p < n && ((name[p] >= 'A' && name[p] <= 'Z') || (name[p] >= 'a' && name[p] <= 'z') || (name[p] >= '0' && name[p] <= '9')))
        p++;
    if (p == n && n >= 4 && n <= 8 && strcasecmp(name + n - 3, "DIR") == 0)
        return 0;
    if (p >= 4 && p <= 8 && p + 2 <= n && n <= p + 3 && name[p] == '.' && strncasecmp(name + p - 3, "VOL", 3) == 0)
    {
        int v = 0;
        for (int k = p + 1; k < n; k++)
        {
            if (name[k] < '0' || name[k] > '9')
                return -1;
            v = v * 10 + name[k] - '0';
        }
        return v < 16 ? 6 + v : -1;
    }
    return -1;
}

static inline uint32_t agiLe32(const uint8_t *p)
{
    return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

// Each file of the game in the zip's directory: what f is given.
static bool agiZipEach(const uint8_t *zip, uint32_t size, void (*f)(void *arg, int file, const uint8_t *entry), void *arg)
{
    if (size < 22)
        return false;
    uint32_t end = size - 22;
    while (agiLe32(zip + end) != 0x06054B50)
    {
        if (end == 0 || size - end > 65557)
            return false;
        end--;
    }
    int      files = zip[end + 10] | (zip[end + 11] << 8);
    uint32_t at    = agiLe32(zip + end + 16);
    for (int i = 0; i < files && at + 46 <= size && agiLe32(zip + at) == 0x02014B50; i++)
    {
        int  len = zip[at + 28] | (zip[at + 29] << 8);
        char name[64];
        if (at + 46 + len > size)
            return false;
        int n = len < 63 ? len : 63;
        memcpy(name, zip + at + 46, (size_t)n);
        name[n] = 0;
        int file = NabuAgi_File(name);
        if (file >= 0)
            f(arg, file, zip + at);
        at += 46u + len + (zip[at + 30] | (zip[at + 31] << 8)) + (zip[at + 32] | (zip[at + 33] << 8));
    }
    return true;
}

typedef struct { uint32_t found, total; } t_AgiCount;

static void agiCount(void *arg, int file, const uint8_t *entry)
{
    t_AgiCount *c = (t_AgiCount *)arg;
    c->found |= 1u << file;
    c->total += (agiLe32(entry + 24) + 3) & ~3u;
}

bool NabuAgi_InZip(const uint8_t *zip, uint32_t size)
{
    t_AgiCount c = { 0, 0 };
    return agiZipEach(zip, size, agiCount, &c) && (c.found & 0x43) == 0x43 && c.total + sizeof(t_NabuAgiDir) <= NAGI_FILES_MAX;
}

// ---------------------------------------------------------------------------
// The keyboard, the AY
// ---------------------------------------------------------------------------
static AGI_HOT int agiHostKey(void)
{
    for (;;)
    {
        int b = NabuConsole_Key();
        if (b < 0)
            return -1;
        if (b >= 0x80 && b < 0x84)
        {
            agiStick = (uint8_t)(b & 3);
            continue;
        }
        if (b >= 0xA0 && b < 0xC0)
        {
            if (agiStick > 1)
                continue;
            bool fire = (b & 0x10) != 0, was = (agiFire >> agiStick) & 1;
            agiFire = (uint8_t)((agiFire & ~(1 << agiStick)) | (fire << agiStick));
            if (fire && !was)
                return 0x110;
            if (!fire && was)
                continue;
            return 0x100 | (b & 0x0F);
        }
        if (b == 0xE8)                                  // SYM: a function key comes.
        {
            agiSym = true;
            continue;
        }
        if (b >= 0xE0 && b < 0xE6)                      // The arrows, >>> and <<<.
            return b;
        if (b == 0xE7)                                  // YES: ENTER
            return '\r';
        if (b == 0xE6)                                  // NO: ESC
            return 0x1B;
        if (b >= 0x80)
            continue;
        if (agiSym)
        {
            agiSym = false;
            if (b >= '1' && b <= '9')
                return 0x200 | (0x3B + b - '1');
            if (b == '0')
                return 0x200 | 0x44;
        }
        return b;
    }
}

static AGI_HOT void agiHostPsg(int reg, int value)
{
    NabuConsole_Psg(agiCpu, (uint8_t)reg, (uint8_t)value);
}

// ---------------------------------------------------------------------------
// Saved games, on the SD card. Only Core 0 may use it: a job for it, and wait.
// ---------------------------------------------------------------------------
typedef struct
{
    bool      write, ok;
    char      path[NAGI_SAVE_LEN + 4];
    uint8_t  *buf;
    uint32_t  len, id;
    int       got;
} t_AgiJob;
static t_AgiJob agiJob;

static void agiJobRun(void *ctx)
{
    t_AgiJob *j = ctx;
    if (j->write)
        j->ok = ESP_writeFile(j->path, j->buf, (int)j->len);
    else
    {
        j->got = ESP_readFileAt(j->path, 0, j->buf, j->len);
        j->ok  = j->got > 0;
    }
    __dmb();
}

static AGI_HOT bool agiJobDo(int slot)
{
    t_Z80CPU     *cpu = agiCpu;
    t_NabuAgiDir *dir = (t_NabuAgiDir *)NAGI_FILES(cpu);
    if (dir->save[0] == 0)
        return false;
    snprintf(agiJob.path, sizeof(agiJob.path), "%s.%d", dir->save, slot);
    for (int tries = 0; tries < 3; tries++)
    {
        t_CoreMsg msg;
        memset(&msg, 0, sizeof(msg));
        msg.type      = MSG_CORE0_JOB;
        msg.context   = &agiJob;
        msg.requestId = ++agiJob.id;
        msg.jobOp.fn  = agiJobRun;
        msg.jobOp.ctx = &agiJob;
        agiJob.ok     = false;
        __dmb();
        if (!queue_try_add(&cpu->requestQueue, &msg))
            continue;
        uint64_t until = time_us_64() + 4000000;
        while (time_us_64() < until)
        {
#ifdef NABU_HOST
            NabuHost_Core0();
#endif
            if (!queue_try_peek(&cpu->responseQueue, &msg) || msg.type != MSG_JOB_COMPLETE)
            {
#ifndef NABU_HOST
                tight_loop_contents();
#endif
                continue;
            }
            queue_try_remove(&cpu->responseQueue, &msg);
            if (msg.context == &agiJob && msg.requestId == agiJob.id)
            {
                __dmb();
                return agiJob.ok;
            }
        }
    }
    return false;
}

// Room for a saved game: after the game's files, in their PSRAM.
static AGI_HOT uint8_t *agiHostSaveBuf(uint32_t *max)
{
    t_NabuAgiDir *dir = (t_NabuAgiDir *)NAGI_FILES(agiCpu);
    uint32_t      end = sizeof(*dir);
    for (int i = 0; i < NAGI_COUNT; i++)
        if (dir->size[i] && dir->at[i] + dir->size[i] > end)
            end = dir->at[i] + dir->size[i];
    end = (end + 3) & ~3u;
    if (end >= NAGI_FILES_MAX)
        return NULL;
    *max = NAGI_FILES_MAX - end;
    return (uint8_t *)dir + end;
}

static AGI_HOT bool agiHostSave(int slot, const uint8_t *buf, uint32_t len)
{
    agiJob.write = true;
    agiJob.buf   = (uint8_t *)buf;
    agiJob.len   = len;
    return agiJobDo(slot);
}

static AGI_HOT int agiHostLoad(int slot, uint8_t *buf, uint32_t len)
{
    agiJob.write = false;
    agiJob.buf   = buf;
    agiJob.len   = len;
    return agiJobDo(slot) ? agiJob.got : -1;
}

// ---------------------------------------------------------------------------
// The machine
// ---------------------------------------------------------------------------
static AGI_HOT void agiUnzipOne(void *arg, int file, const uint8_t *entry)
{
    t_NabuAgiDir  *dir = (t_NabuAgiDir *)arg;
    const uint8_t *zip = agiZip;
    uint32_t       zsize = agiZipSize, want = agiLe32(entry + 24), packed = agiLe32(entry + 20), at = agiLe32(entry + 42);
    int            method = entry[10] | (entry[11] << 8);
    uint8_t       *out = (uint8_t *)dir + agiZipAt;

    if (dir->size[file] != 0 || at + 30 > zsize || agiLe32(zip + at) != 0x04034B50)
        return;
    at += 30u + (zip[at + 26] | (zip[at + 27] << 8)) + (zip[at + 28] | (zip[at + 29] << 8));
    if (at > zsize || packed > zsize - at || agiZipAt + want > NAGI_FILES_MAX)
        return;
    if (method == 0 && packed == want)
        memcpy(out, zip + at, want);
    else if (method != 8 || !zipInflate(zip + at, packed, out, want))
        return;
    dir->size[file] = want;
    dir->at[file]   = agiZipAt;
    agiZipAt       += (want + 3) & ~3u;
}

static AGI_HOT void agiUnzip(t_NabuAgiDir *dir, const uint8_t *zip, uint32_t size)
{
    char save[NAGI_SAVE_LEN];
    memcpy(save, dir->save, sizeof(save));
    memset(dir, 0, sizeof(*dir));
    memcpy(dir->save, save, sizeof(save));
    agiZip     = zip;
    agiZipSize = size;
    agiZipAt   = sizeof(*dir);
    agiZipEach(zip, size, agiUnzipOne, dir);
    dir->magic = NAGI_MAGIC;
}

void AGI_HOT NabuAgi_Line(t_Z80CPU *cpu)
{
    if (!agiOn || !picStep(cpu))
        return;
    PIC_LINE(cpu);
    if (picY == 0)
        agiFrame();
    if (picY == 240)
    {
        if (PIC_DUE())
        {
            if (agiDirty)
                agiDraw(picBuf);
            PIC_SHOW(cpu);
        }
#ifdef NABU_HOST
        NabuHost_AgiFrame();
#endif
    }
}

#ifndef NABU_HOST
void AGI_HOT NabuAgi_Run(t_Z80CPU *cpu)
{
    NabuAgi_Line(cpu);
    picPace();
}
#endif

void AGI_HOT NabuAgi_Start(t_Z80CPU *cpu, const uint8_t *zip, uint32_t size)
{
    static const uint16_t ega[16] = { 0x000, 0x00A, 0x0A0, 0x0AA, 0xA00, 0xA0A, 0xA50, 0xAAA, 0x555, 0x55F, 0x5F5, 0x5FF, 0xF55, 0xF5F, 0xFF5, 0xFFF };
    t_NabuAgiDir *dir = (t_NabuAgiDir *)NAGI_FILES(cpu);

    agiCpu  = cpu;
    agiGone = false;
    if (zip != NULL && size > 4 && zip[0] == 'P' && zip[1] == 'K')
        agiUnzip(dir, zip, size);
    for (int i = 0; i < NAGI_COUNT; i++)
    {
        bool ok = dir->magic == NAGI_MAGIC && dir->size[i] > 0;
        agiF[i]    = ok ? (uint8_t *)dir + dir->at[i] : NULL;
        agiFLen[i] = ok ? dir->size[i] : 0;
    }
    // AGI v3: the four directories are in the one file, after four offsets to them.
    agiV3 = false;
    memset(agiLzc, 0, sizeof(agiLzc));
    agiAr[0] = agiAr[1] = NULL;
    agiArAt[0] = agiArAt[1] = 0;
    agiLzN = agiLzFail = agiFlushes = 0;
    if (agiF[0] != NULL && agiF[1] == NULL && agiFLen[0] >= 8 && (agiF[0][0] | (agiF[0][1] << 8)) == 8)
    {
        uint8_t *d = agiF[0];
        uint32_t o[5];
        bool     ok = true;
        for (int k = 0; k < 4; k++)
            o[k] = (uint32_t)(d[2 * k] | (d[2 * k + 1] << 8));
        o[4] = agiFLen[0];
        for (int k = 0; k < 4; k++)
            ok = ok && o[k] <= o[k + 1];
        if (ok)
        {
            for (int k = 0; k < 4; k++)
            {
                agiF[k]    = d + o[k];
                agiFLen[k] = o[k + 1] - o[k] > 768 ? 768 : o[k + 1] - o[k];
            }
            agiV3 = true;
            // The arena: the cartridge's banks (a zip there is unpacked by now: a reset finds the files),
            // and past the files and room for a saved game.
            uint8_t *cart = &cpu->_z80PSRAM->RAM[NABU_MSX_CART_BANK * MEMORY_PAGE_SIZE];
            cart[0] = cart[1] = 0;
            agiWork     = cart;
            agiAr[0]    = cart + AGI_WORK_MAX;
            agiArLen[0] = NABU_CON_CART_BANKS * MEMORY_PAGE_SIZE - AGI_WORK_MAX;
            uint32_t end = sizeof(*dir);
            for (int i = 0; i < NAGI_COUNT; i++)
                if (dir->size[i] && dir->at[i] + dir->size[i] > end)
                    end = dir->at[i] + dir->size[i];
            end = ((end + 3) & ~3u) + 65536u;
            if (end + 4096 < NAGI_FILES_MAX)
            {
                agiAr[1]    = (uint8_t *)dir + end;
                agiArLen[1] = NAGI_FILES_MAX - end;
            }
        }
    }
    agiSym   = false;
    agiStick = agiFire = 0;
    agiStart();
    memset(picRgb, 0, sizeof(picRgb));
    for (int i = 0; i < 16; i++)
        picRgb[i] = ega[i];
    picRgbNew = true;
    PIC_BEGIN();
    picTimeStart();
    picStart(cpu);
    for (int y = 0; y < PIC_LINES; y++)
        picLine[y].on = true;
    picBorder  = 0;
    agiDraw(picBuf);
    agiOn      = true;
    f18Restore = true;
}

void NabuAgi_Stop(t_Z80CPU *cpu)
{
    (void)cpu;
    agiOn = false;
}
