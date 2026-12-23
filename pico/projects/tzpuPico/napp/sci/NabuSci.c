/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuSci.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - Sierra's SCI1 (VGA) games, such as Space Quest 1 VGA, with an F18A or a PICO9918
//
//                  The interpreter is NabuSci.inl and what it includes. How SCI works (the resources,
//                  the virtual machine, the kernel calls, the drawing rules) is known from ScummVM's SCI
//                  engine (GPLv2 or later, by the ScummVM team); the code is written for this machine.
//
//                  The game is a folder with RESOURCE.MAP and RESOURCE.00n, chosen in the menu by its
//                  RESOURCE.MAP. The resources stay on the SD card: Core 0 reads what is wanted, and what
//                  is unpacked is kept in PSRAM. Saved games are written to the same folder.
//
//                  The 320x200 screen is shown as 256x200 (a column in five is left out) by NabuPic.inl.
//
//                  Keys: the NABU's are the PC's. The arrows walk, YES is ENTER, NO is ESC, SYM and then
//                  1-9, 0 are F1-F10. The joystick moves the pointer, its button clicks.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifdef NAPP_PLUGIN                                     // Built into a .nap (napp/sci): napp_fw.h is the firmware.
#include "napp_fw.h"
#include "drivers/NABU/NabuSci.h"
#else
#include "Z80CPU.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <stdlib.h>
#include <math.h>
#include <pico/stdlib.h>
#ifndef NABU_HOST
#include "hardware/irq.h"
#include "hardware/sync.h"
#include "hardware/timer.h"
#endif
#include "intercore.h"
#include "ESP.h"
#include "drivers/NABU/NabuPC.h"
#include "drivers/NABU/NabuConsole.h"
#include "drivers/NABU/NabuF18A.h"
#include "drivers/NABU/NabuSci.h"
#include "drivers/NABU/NabuMenu.h"
#endif

#ifndef NABU_HOST
#define SCI_HOT         __attribute__((section(".time_critical.sci")))
#define SCI_BIG         __attribute__((section(".psram.sci")))
#else
#define SCI_HOT
#endif

#define PIC_COLOURS     256
#define PIC_PIX         uint8_t
#define PIC_OVER_LAST
#ifdef NFW_QUEUE
#define PIC_DEFER                                       // What is seen changes in the blank (NabuPic.inl picCommit, picOut).
#define PIC_OUT
#endif
#include "NabuPic.inl"
#include "NabuSci.inl"

static bool       sciOn, sciOk, sciSym, sciBegin;
static t_Z80CPU  *sciCpu;
static uint32_t   sciTicks;
static char       sciFolder[MAX_IC_FILENAME_LEN];
static uint8_t    sciHeapMem[65536 + 16] __attribute__((aligned(4)));
static uint8_t    sciStickSel, sciStick[2];
static int        sciStickHeld;
static uint16_t   sciCol[256];                          // The column of the game's screen each of ours shows.

bool NabuSci_IsMap(const char *name)
{
    const char *slash = strrchr(name, '/');
    return strcasecmp(slash != NULL ? slash + 1 : name, "RESOURCE.MAP") == 0;
}

// ---------------------------------------------------------------------------
// The SD card. Only Core 0 may use it: a job for it, and wait.
// ---------------------------------------------------------------------------
enum { SJ_READ, SJ_SIZE, SJ_WRITE, SJ_DIR };
typedef struct
{
    uint8_t   op;
    bool      ok;
    char      path[MAX_IC_FILENAME_LEN];
    uint32_t  at, len;
    uint8_t  *buf;
    int       got;
    uint32_t  id;
} t_SciJob;
static t_SciJob sciJob;

static void sciJobRun(void *ctx)
{
    t_SciJob *j = ctx;
    bool      dir = false;
    switch (j->op)
    {
    case SJ_READ:
        j->got = ESP_readFileAt(j->path, j->at, j->buf, j->len);
        j->ok  = j->got >= 0;
        break;
    case SJ_SIZE:
        j->ok  = ESP_fileSize(j->path, &j->len, &dir) && !dir;
        break;
    case SJ_WRITE:
        j->ok  = ESP_writeFile(j->path, j->buf, (int)j->len);
        break;
    case SJ_DIR:
        j->got = ESP_readDirAt(j->path, j->at, (char *)j->buf, (int)j->len);
        j->ok  = j->got >= 0;
        break;
    }
    __dmb();
}

static SCI_HOT bool sciJobDo(void)
{
    t_Z80CPU *cpu = sciCpu;
    for (int tries = 0; tries < 3; tries++)
    {
        t_CoreMsg msg;
        memset(&msg, 0, sizeof(msg));
        msg.type      = MSG_CORE0_JOB;
        msg.context   = &sciJob;
        msg.requestId = ++sciJob.id;
        msg.jobOp.fn  = sciJobRun;
        msg.jobOp.ctx = &sciJob;
        sciJob.ok     = false;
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
            queue_try_remove(&cpu->responseQueue, &msg);        // Nothing else is waiting while a game runs.
            if (msg.context == &sciJob && msg.requestId == sciJob.id)
            {
                __dmb();
                return sciJob.ok;
            }
        }
    }
    return false;
}

static SCI_HOT void sciPath(const char *name)
{
    snprintf(sciJob.path, sizeof(sciJob.path), "%s/%s", sciFolder, name);
}

static SCI_HOT int sciHostRead(int vol, uint32_t at, void *buf, uint32_t len)
{
    char name[16];
    if (vol == -1)
        strcpy(name, "RESOURCE.MAP");
    else if (vol == -2)
        strcpy(name, "MESSAGE.MAP");
    else if (vol == SCI_VOL_MSG)
        strcpy(name, "RESOURCE.MSG");
    else if (vol >= SCI_VOL_PATCH && vol < SCI_VOL_PATCH + SCI_PATS)
        snprintf(name, sizeof(name), "%u.%s", (unsigned)sciPat[vol - SCI_VOL_PATCH].num, sciPatExt[sciPat[vol - SCI_VOL_PATCH].type]);
    else if (vol >= 0 && vol < SCI_VOL_MSG)
        snprintf(name, sizeof(name), "RESOURCE.%03d", vol);
    else
        return -1;
    sciPath(name);
    sciJob.op  = SJ_READ;
    sciJob.at  = at;
    sciJob.len = len;
    sciJob.buf = buf;
    sciJob.got = 0;
    return sciJobDo() ? sciJob.got : -1;
}

static int sciHostDir(uint32_t start, char *buf, int len)
{
    snprintf(sciJob.path, sizeof(sciJob.path), "%s", sciFolder);
    sciJob.op  = SJ_DIR;
    sciJob.at  = start;
    sciJob.len = (uint32_t)len;
    sciJob.buf = (uint8_t *)buf;
    sciJob.got = 0;
    return sciJobDo() ? sciJob.got : -1;
}

// The game's own files. One may be written at a time: it is kept in PSRAM until it is closed.
#define SCI_HFILES   4
typedef struct { bool on, write; char name[16]; uint32_t pos, size; } t_SciHf;
static t_SciHf sciHf[SCI_HFILES];

static SCI_HOT int sciHostOpen(const char *name, int mode)
{
    int h = -1;
    for (int i = 0; i < SCI_HFILES && h < 0; i++)
        if (!sciHf[i].on)
            h = i;
    if (h < 0 || strlen(name) >= sizeof(sciHf[0].name))
        return -1;
    if (mode != 0)
        for (int i = 0; i < SCI_HFILES; i++)
            if (sciHf[i].on && sciHf[i].write)
                return -1;
    t_SciHf *f = &sciHf[h];
    memset(f, 0, sizeof(*f));
    strcpy(f->name, name);
    sciPath(name);
    sciJob.op = SJ_SIZE;
    bool there = sciJobDo();
    f->size = there ? sciJob.len : 0;
    if (mode == 0 && !there)
        return -1;
    if (mode == 2 && !there)
        return -1;
    if (mode == 1)
        f->size = 0;
    if (mode == 2)
    {
        if (f->size > NSCI_FILE_MAX)
            return -1;
        sciPath(name);
        sciJob.op  = SJ_READ;
        sciJob.at  = 0;
        sciJob.len = f->size;
        sciJob.buf = NSCI_MEM(sciCpu, NSCI_FILE);
        if (f->size > 0 && (!sciJobDo() || (uint32_t)sciJob.got != f->size))
            return -1;
    }
    f->write = mode != 0;
    f->on    = true;
    return h;
}

static SCI_HOT int sciHostFRead(int h, void *buf, uint32_t n)
{
    t_SciHf *f = &sciHf[h];
    if (f->pos >= f->size)
        return 0;
    if (n > f->size - f->pos)
        n = f->size - f->pos;
    if (f->write)
    {
        memcpy(buf, NSCI_MEM(sciCpu, NSCI_FILE) + f->pos, n);
        f->pos += n;
        return (int)n;
    }
    sciPath(f->name);
    sciJob.op  = SJ_READ;
    sciJob.at  = f->pos;
    sciJob.len = n;
    sciJob.buf = buf;
    if (!sciJobDo() || sciJob.got < 0)
        return 0;
    f->pos += (uint32_t)sciJob.got;
    return sciJob.got;
}

static SCI_HOT int sciHostFWrite(int h, const void *buf, uint32_t n)
{
    t_SciHf *f = &sciHf[h];
    if (!f->write || f->pos >= NSCI_FILE_MAX)
        return 0;
    if (n > NSCI_FILE_MAX - f->pos)
        n = NSCI_FILE_MAX - f->pos;
    memcpy(NSCI_MEM(sciCpu, NSCI_FILE) + f->pos, buf, n);
    f->pos += n;
    if (f->pos > f->size)
        f->size = f->pos;
    return (int)n;
}

static SCI_HOT int32_t sciHostFSeek(int h, int32_t off, int whence)
{
    t_SciHf *f = &sciHf[h];
    int32_t    to = whence == SEEK_CUR ? (int32_t)f->pos + off : whence == SEEK_END ? (int32_t)f->size + off : off;
    if (to < 0)
        to = 0;
    f->pos = (uint32_t)to;
    return to;
}

static SCI_HOT void sciHostFClose(int h)
{
    t_SciHf *f = &sciHf[h];
    if (f->on && f->write)
    {
        sciPath(f->name);
        sciJob.op  = SJ_WRITE;
        sciJob.buf = NSCI_MEM(sciCpu, NSCI_FILE);
        sciJob.len = f->size;
        if (!sciJobDo())
            debugf("NabuSci: %s was not written\r\n", f->name);
    }
    f->on = false;
}

static SCI_HOT bool sciHostFDelete(const char *name)
{
    (void)name;
    return false;                                       // The ESP32 cannot.
}

static SCI_HOT uint32_t sciHostTicks(void)
{
    return sciTicks + sciTickSkew;
}

static void sciHostLog(const char *text)
{
    debugf("NabuSci: %s\r\n", text);
#ifdef NABU_HOST
    extern void NabuHost_Log(const char *text);
    NabuHost_Log(text);
#endif
}

// ---------------------------------------------------------------------------
// The AY: the notes' registers; and a sample on channel C, its tone and noise off and its volume
// as a 4-bit DAC, a level for each byte. The samples are played by an interrupt of Core 1's (TIMER1's
// alarm 1) as the game goes on: the bus is the interrupt's whenever it is not in a transfer
// (Z80CPU's physical I/O and NabuConsole_Psg() keep interrupts off for theirs). In MAME, one a line.
// ---------------------------------------------------------------------------
#define SCI_PCM_ALARM   1
static uint8_t           *sciPcmBuf;
static volatile uint32_t  sciPcmLen, sciPcmPos;        // sciPcmLen 0: none playing.
static uint32_t           sciPcmRate;
static uint8_t            sciPcmLvl[256];

static SCI_HOT void sciHostPsg(int reg, int value)
{
    if (sciPcmLen && reg == 8 + SCI_PCM_CH)
        return;
    if (sciPcmLen && reg == 7)
        value |= 0x09 << SCI_PCM_CH;
    NabuConsole_Psg(sciCpu, (uint8_t)reg, (uint8_t)value);
}

static void __func_in_RAM(sciPcmEnd)(void)
{
    sciPcmLen = 0;
    Z80CPU_writePhysicalIO(sciCpu, NABU_IO_PSG_ADDR, 8 + SCI_PCM_CH);
    Z80CPU_writePhysicalIO(sciCpu, NABU_IO_PSG_DATA, 0);
}

#ifndef NABU_HOST
static uint32_t sciPcmNext, sciPcmFrac, sciPcmStep;    // The next sample's time (us, 1/256 us), and between.
static bool     sciPcmIrq;

static void __func_in_RAM(sciPcmIsr)(void)
{
    timer1_hw->intr = 1u << SCI_PCM_ALARM;
    uint32_t pos = sciPcmPos;
    if (sciPcmLen == 0)
        return;
    if (pos >= sciPcmLen)
    {
        sciPcmEnd();
        return;
    }
    Z80CPU_writePhysicalIO(sciCpu, NABU_IO_PSG_ADDR, 8 + SCI_PCM_CH);
    Z80CPU_writePhysicalIO(sciCpu, NABU_IO_PSG_DATA, sciPcmBuf[pos]);
    sciPcmPos   = pos + 1;
    sciPcmFrac += sciPcmStep;
    sciPcmNext += sciPcmFrac >> 8;
    sciPcmFrac &= 255;
    if ((int32_t)(sciPcmNext - timer1_hw->timerawl) < 3)  // Late (a long transfer): on from now.
        sciPcmNext = timer1_hw->timerawl + 3;
    timer1_hw->alarm[SCI_PCM_ALARM] = sciPcmNext;
}
#else
static uint32_t sciPcmAcc;

static void sciPcmPump(void)                            // A line, 1/15720 s.
{
    if (sciPcmLen == 0)
        return;
    uint32_t pos = sciPcmPos;
    for (sciPcmAcc += sciPcmRate; sciPcmAcc >= 15720; sciPcmAcc -= 15720)
        pos++;
    if (pos == sciPcmPos)
        return;
    sciPcmPos = pos;
    if (pos >= sciPcmLen)
    {
        sciPcmEnd();
        return;
    }
    Z80CPU_writePhysicalIO(sciCpu, NABU_IO_PSG_ADDR, 8 + SCI_PCM_CH);
    Z80CPU_writePhysicalIO(sciCpu, NABU_IO_PSG_DATA, sciPcmBuf[pos]);
}
#endif

static SCI_HOT void sciHostPcm(const uint8_t *pcm, uint32_t len, uint32_t rate)
{
    if (sciPcmLen)
        sciPcmEnd();
    NabuConsole_PsgForget(8 + SCI_PCM_CH);
    NabuConsole_PsgForget(7);
    if (pcm == NULL || len == 0 || rate == 0)
        return;
    if (sciPcmLvl[255] == 0)                            // The AY's levels are 3 dB apart: 15 + 2 log2(amplitude).
        for (int i = 0; i < 256; i++)
        {
            int l = i == 0 ? 0 : (int)(15.0f + 2.0f * log2f((float)i / 255.0f) + 0.5f);
            sciPcmLvl[i] = (uint8_t)(l < 0 ? 0 : l > 15 ? 15 : l);
        }
    if (len > NSCI_PCM_MAX)
        len = NSCI_PCM_MAX;
    char text[48];
    snprintf(text, sizeof(text), "sample, %u bytes at %u Hz", (unsigned)len, (unsigned)rate);
    sciHostLog(text);
    for (uint32_t i = 0; i < len; i++)
        sciPcmBuf[i] = sciPcmLvl[pcm[i]];
    NabuConsole_Psg(sciCpu, 7, (uint8_t)(0x40 | 0x3F));   // Channel C: no tone, no noise.
    sciPcmPos  = 0;
    sciPcmRate = rate;
#ifndef NABU_HOST
    if (!sciPcmIrq)                                     // Here, on Core 1: its interrupt.
    {
        irq_set_exclusive_handler(TIMER1_IRQ_1, sciPcmIsr);
        irq_set_enabled(TIMER1_IRQ_1, true);
        sciPcmIrq = true;
    }
    hw_set_bits(&timer1_hw->inte, 1u << SCI_PCM_ALARM);
    sciPcmStep = (uint32_t)(256000000u / rate);
    sciPcmFrac = 0;
    sciPcmNext = timer1_hw->timerawl + 20;
    sciPcmLen  = len;
    timer1_hw->alarm[SCI_PCM_ALARM] = sciPcmNext;
#else
    sciPcmAcc = 0;
    sciPcmLen = len;
#endif
}

// ---------------------------------------------------------------------------
// The keyboard and the joystick
// ---------------------------------------------------------------------------
static uint32_t sciKeyUpAt;                            // When the last key's release is given (SCI1.1).

static SCI_HOT void sciKeys(void)
{
    if (sciKeyUpAt && sciHostTicks() >= sciKeyUpAt)
    {
        sciPushEvent(8, 0x8000, 0);
        sciKeyUpAt = 0;
    }
    for (;;)
    {
        int b = NabuConsole_Key();
        if (b < 0)
            return;
        if (b >= 0x80 && b < 0x84)
        {
            sciStickSel = (uint8_t)(b & 3);
            continue;
        }
        if (b >= 0xA0 && b < 0xC0)
        {
            if (sciStickSel > 1)
                continue;
            bool was = ((sciStick[0] | sciStick[1]) & 0x10) != 0;
            sciStick[sciStickSel] = (uint8_t)(b & 0x1F);
            bool fire = ((sciStick[0] | sciStick[1]) & 0x10) != 0;
            if (fire && !was)
                sciPushEvent(1, 0, 0);
            if (!fire && was)
                sciPushEvent(2, 0, 0);
            continue;
        }
        if (b == 0xE8)                                  // SYM: a function key comes.
        {
            sciSym = true;
            continue;
        }
        uint16_t msg = 0, mod = 0;
        switch (b)
        {
        case 0xE0: msg = 0x4D00; break;                 // Right
        case 0xE1: msg = 0x4B00; break;                 // Left
        case 0xE2: msg = 0x4800; break;                 // Up
        case 0xE3: msg = 0x5000; break;                 // Down
        case 0xE4: msg = 9;      break;                 // >>>: TAB
        case 0xE5: msg = 0x0F00; break;                 // <<<: shift TAB
        case 0xE6: msg = 27;     break;                 // NO
        case 0xE7: msg = 13;     break;                 // YES
        case 0x7F: msg = 8;      break;
        default:
            if (b >= 0x80)
                continue;
            msg = (uint16_t)b;
            if (sciSym)                                 // SYM: digits are F1-F10, a letter is with Alt (Ctrl too, if
            {                                           // it was held: Ctrl Alt X is SYM, Ctrl X), as a PC's scan code.
                static const uint8_t scan[26] = { 0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
                                                  0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C };
                int l = b >= 'a' && b <= 'z' ? b - 'a' : b >= 'A' && b <= 'Z' ? b - 'A' : b >= 1 && b <= 26 ? b - 1 : -1;
                if (b >= '1' && b <= '9')
                    msg = (uint16_t)((0x3B + b - '1') << 8);
                else if (b == '0')
                    msg = 0x4400;
                else if (l >= 0)
                {
                    msg = (uint16_t)(scan[l] << 8);
                    mod = b <= 26 ? 0x0C : 0x08;        // Ctrl 4, Alt 8.
                }
            }
            break;
        }
        sciSym = false;
        if (sciKeyUpAt)
            sciPushEvent(8, 0x8000, 0);
        sciPushEvent(4, msg, mod);
        if (sciV11)                                     // The keys say nothing of their release: SCI1.1 waits for it
            sciKeyUpAt = sciHostTicks() + 6;            // (KQ6's buttons), so it comes a little later, as IBM's driver's.
    }
}

// NABU joystick bits 0-3: left, down, right, up.
static bool sciPointerSeen;                             // Shown once moved: there is no mouse, and it would sit on the text.

static SCI_HOT void sciPointer(void)
{
    uint8_t s = (uint8_t)((sciStick[0] | sciStick[1]) & 0x0F);
    if (s == 0)
    {
        sciStickHeld = 0;
        return;
    }
    sciPointerSeen = true;
    int step = sciStickHeld < 8 ? 1 : sciStickHeld < 24 ? 3 : 5;
    sciStickHeld++;
    int x = sciMouseX + ((s & 4) ? step : 0) - ((s & 1) ? step : 0);
    int y = sciMouseY + ((s & 2) ? step : 0) - ((s & 8) ? step : 0);
    sciMouseX = (int16_t)(x < 0 ? 0 : x > SCI_W - 1 ? SCI_W - 1 : x);
    sciMouseY = (int16_t)(y < 0 ? 0 : y > SCI_H - 1 ? SCI_H - 1 : y);
}

// ---------------------------------------------------------------------------
// The picture
// ---------------------------------------------------------------------------
#define SCI_TOP     20                                  // 200 lines in the middle of 240.
#define SCI_CUR     32
static uint8_t    sciCurPix[SCI_CUR * SCI_CUR], sciCurOn[SCI_CUR * SCI_CUR];
static int        sciCurW, sciCurH, sciCurX, sciCurY;
static int16_t    sciCurView = -2, sciCurLoop, sciCurCel;
static int8_t     sciCurType = -2;

// The pointer's picture, when it has changed.
static SCI_HOT void sciCursorMake(void)
{
    if (sciCurView == sciCursorView && sciCurLoop == sciCursorLoop && sciCurCel == sciCursorCel && sciCurType == sciSetCursorType)
        return;
    sciCurView = sciCursorView;
    sciCurLoop = sciCursorLoop;
    sciCurCel  = sciCursorCel;
    sciCurType = (int8_t)sciSetCursorType;
    sciCurW = sciCurH = 0;
    memset(sciCurOn, 0, sizeof(sciCurOn));
    if (sciSetCursorType == 1)
    {
        t_SciCel       c;
        const uint8_t *map = NULL;
        const uint8_t *px = sciCelBits(sciCursorView, sciCursorLoop, sciCursorCel, &c, &map);
        if (px == NULL)
            return;
        sciCurW = c.w < SCI_CUR ? c.w : SCI_CUR;
        sciCurH = c.h < SCI_CUR ? c.h : SCI_CUR;
        sciCurX = c.w / 2;
        sciCurY = c.h / 2;
        for (int y = 0; y < sciCurH; y++)
            for (int x = 0; x < sciCurW; x++)
            {
                uint8_t p = px[y * c.w + x];
                if (p == c.key)
                    continue;
                sciCurPix[y * SCI_CUR + x] = map ? map[p] : p;
                sciCurOn[y * SCI_CUR + x]  = 1;
            }
        return;
    }
    uint32_t       len;
    const uint8_t *r = sciLoad(SR_CURSOR, sciCursorView < 0 ? 999 : sciCursorView, &len);
    if (r == NULL || len < 68)
        return;
    sciCurW = sciCurH = 16;
    sciCurX = (int16_t)sciLe16(r);
    sciCurY = (int16_t)sciLe16(r + 2);
    for (int y = 0; y < 16; y++)
    {
        uint16_t a = (uint16_t)((r[4 + 2 * y] << 8) | r[5 + 2 * y]), b = (uint16_t)((r[36 + 2 * y] << 8) | r[37 + 2 * y]);
        for (int x = 0; x < 16; x++)
        {
            int c = (((a >> (15 - x)) & 1) << 1) | ((b >> (15 - x)) & 1);
            if (c == 2)
                continue;
            sciCurPix[y * SCI_CUR + x] = c == 0 ? 0 : c == 1 ? SCI_WHITE : 7;
            sciCurOn[y * SCI_CUR + x]  = 1;
        }
    }
}

static SCI_HOT void sciDraw(void)
{
    bool changed = false;
    for (int i = 0; i < 256; i++)
    {
        uint16_t v = (uint16_t)(((sciScrPal[i][0] >> 4) << 8) | ((sciScrPal[i][1] >> 4) << 4) | (sciScrPal[i][2] >> 4));
        if (picRgb[i] != v)
        {
            picRgb[i] = v;
            changed   = true;
        }
    }
    if (changed)
        picRgbNew = true;
    for (int y = 0; y < SCI_H; y++)
    {
        // Five columns to four: the fourth and fifth make one. When they differ, the one of the two colours that is
        // rarer around them (a letter's stroke, not the paper it is on), so that a line a pixel wide is not lost.
        const uint8_t *s   = sciDisp + y * SCI_W;
        uint8_t       *row = picBuf[SCI_TOP + y];
        for (int x = 0; x < 256; x += 4, s += 5)
        {
            row[x]     = s[0];
            row[x + 1] = s[1];
            row[x + 2] = s[2];
            uint8_t a = s[3], b = s[4];
            if (a != b)
            {
                uint8_t next = x < 252 ? s[5] : b;
                int     na = (s[1] == a) + (s[2] == a) + (next == a), nb = (s[1] == b) + (s[2] == b) + (next == b);
                a = nb < na || (nb == na && a == s[2]) ? b : a;
            }
            row[x + 3] = a;
        }
    }
    if (!sciCursorOn || !sciPointerSeen)
        return;
    sciCursorMake();
    int left = sciMouseX - sciCurX, top = sciMouseY - sciCurY;
    for (int y = 0; y < sciCurH; y++)
    {
        int sy = top + y;
        if (sy < 0 || sy >= SCI_H)
            continue;
        uint8_t *row = picBuf[SCI_TOP + sy];
        int      from = left * 4 / 5 - 1, to = (left + sciCurW) * 4 / 5 + 1;
        for (int x = from < 0 ? 0 : from; x <= to && x < 256; x++)
        {
            int cx = sciCol[x] - left;
            if (cx >= 0 && cx < sciCurW && sciCurOn[y * SCI_CUR + cx])
                row[x] = sciCurPix[y * SCI_CUR + cx];
        }
    }
}

// A frame of the game: what came in, and its scripts until they wait.
static SCI_HOT void sciFrame(void)
{
    sciTicks++;
    sciKeys();
    sciPointer();
    if (sciBegin)                                       // Not in NabuSci_Start: that may be in a job of Core 0's.
    {
        sciBegin = false;
        sciOk    = sciStart();
        if (!sciOk)
            debugf("NabuSci: %s cannot start: %s\r\n", sciFolder, sciErr != NULL ? sciErr : "?");
    }
    if (!sciOk || sciHalt)
        return;
    sciTimePolls = 0;
    if (sciYield && sciHostTicks() < sciWaitUntil)
        return;
    sciYield    = false;
    sciRunSteps = 0;
    for (int i = 0; i < 4 && !sciYield && !sciHalt && sciXsN > 0; i++)
    {
        sciRun();
        if (sciAbort)
            sciService();
    }
    if (sciXsN == 0 && !sciHalt)
    {
        sciHalt = true;
        sciErr  = "the game has ended";
        sciHostLog(sciErr);
        NabuMenu_Return(sciCpu);                        // Quit: back to the SD card's browser.
        return;
    }
    if (sciHalt)
        sciHostLog(sciErr != NULL ? sciErr : "stopped");
}

void SCI_HOT NabuSci_Line(t_Z80CPU *cpu)
{
    if (!sciOn)
        return;
#ifdef NABU_HOST
    sciPcmPump();
#endif
    if (!picStep(cpu))
        return;
    PIC_LINE(cpu);
    if (picY == 0)
    {
        sciFrame();
        if (sciOk && !sciHalt)
            sciSndFrame();
    }
    if (picY == 240)
    {
        if (PIC_DUE())
        {
            if (sciOk)
                sciDraw();
            PIC_SHOW(cpu);
        }
#ifdef NABU_HOST
        NabuHost_SciFrame();
#endif
    }
}

#ifndef NABU_HOST
void SCI_HOT NabuSci_Run(t_Z80CPU *cpu)
{
    NabuSci_Line(cpu);
    picPace();
}
#endif

void NabuSci_Start(t_Z80CPU *cpu, const char *folder)
{
    sciCpu = cpu;
    snprintf(sciFolder, sizeof(sciFolder), "%s", folder);
    for (int x = 0; x < 256; x++)
        sciCol[x] = (uint16_t)(x * 5 / 4);
    memset(sciHf, 0, sizeof(sciHf));
    sciSym       = false;
    sciStickSel  = 0;
    sciStick[0]  = sciStick[1] = 0;
    sciStickHeld = 0;
    sciTicks     = 0;
    sciPointerSeen = false;
    sciTickSkew  = 0;
    sciCurView   = -2;
    sciCurType   = -2;

    sciHeap     = sciHeapMem;
    sciVis      = NSCI_MEM(cpu, NSCI_VIS);
    sciPri      = NSCI_MEM(cpu, NSCI_PRI);
    sciCtl      = NSCI_MEM(cpu, NSCI_CTL);
    sciScratch  = NSCI_MEM(cpu, NSCI_SCRATCH);
    sciPool     = NSCI_MEM(cpu, NSCI_POOL);
    sciPoolSize = NSCI_POOL_SIZE;
    sciPcmBuf   = NSCI_MEM(cpu, NSCI_PCM);
    sciPcmLen   = 0;
    memset(sciHeap, 0, sizeof(sciHeapMem));

    memset(picRgb, 0, sizeof(picRgb));
    picRgbNew = true;
    memset(picBuf, 0, sizeof(picBuf));
    PIC_BEGIN();
    picTimeStart();
    picStart(cpu);
#ifdef PIC_TMS
    picTmsTop = SCI_TOP;                                    // A TMS9918A's 192 lines.
    picTmsH   = 200;
#endif
    for (int y = 0; y < PIC_LINES; y++)
        picLine[y].on = true;
    picBorder = 0;

    sciOk      = false;
    sciBegin   = true;
    sciOn      = true;
    f18Restore = true;
}

void NabuSci_Stop(t_Z80CPU *cpu)
{
    sciOn = false;
#ifndef NABU_HOST
    hw_clear_bits(&timer1_hw->inte, 1u << SCI_PCM_ALARM);   // No more of its interrupts: its code may go.
    timer1_hw->intr = 1u << SCI_PCM_ALARM;
#endif
    if (sciPcmLen)
        sciPcmEnd();
    for (int r = 8; r < 11; r++)
        NabuConsole_Psg(cpu, (uint8_t)r, 0);
}
