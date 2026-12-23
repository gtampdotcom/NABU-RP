/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuAwe.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - Another World (Out of This World): the Amiga, Atari ST and PC releases, with an
//                  F18A or a PICO9918
//
//                  How the game works (its resources and their packing, the virtual machine and its 64
//                  tasks, the polygons, the music modules) is known from ScummVM's AWE engine (GPLv3 or
//                  later, by the ScummVM team, from Gregory Montoir's rawgl); the code is that engine's,
//                  rewritten in C for this machine. Its tables are NabuAweData.inl.
//
//                  The game is a folder with its BANK01 to BANK0D (and MEMLIST.BIN on a PC), chosen in the
//                  menu by BANK01 or MEMLIST.BIN. The banks stay on the SD card: Core 0 reads what is wanted,
//                  and it is unpacked into PSRAM, as the original did into its 1M. The copy protection is
//                  passed over: it starts with the introduction.
//
//                  The 320x200 screen is shown as 256x200 (a column in five is left out) by NabuPic.inl.
//
//                  Sound: the effects are samples, played on the AY's channel C as a 4-bit DAC by an
//                  interrupt, as an SCI game's are; the music's instruments are samples too, and each
//                  note is a tone on the other channels (on C as well when no effect plays), at the pitch
//                  its sample has (found by autocorrelation), a drum as noise.
//
//                  Keys: the arrows and the joystick move, up jumps; its button, YES or the space bar is
//                  the action (hold it to run, or to charge the gun). C gives the password screen, where
//                  the letters and DEL are typed.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifdef NAPP_PLUGIN                                     // Built into a .nap (napp/awe): napp_fw.h is the firmware.
#include "napp_fw.h"
#include "drivers/NABU/NabuAwe.h"
#else
#include "Z80CPU.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>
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
#include "drivers/NABU/NabuAwe.h"
#endif

#ifndef NABU_HOST
#define AWE_HOT         __attribute__((section(".time_critical.awe")))
#else
#define AWE_HOT
#endif

#define PIC_COLOURS     256
#define PIC_PIX         uint8_t
#ifdef NFW_QUEUE
#define PIC_DEFER                                       // What is seen changes in the blank (NabuPic.inl picCommit, picOut).
#define PIC_OUT
#endif
#include "NabuPic.inl"
#include "NabuAweData.inl"

#define AWE_W           320
#define AWE_H           200
#define AWE_TOP         20                              // 200 lines in the middle of 240.
#define AWE_ENTRIES     146
#define AWE_PCM_CH      2

enum { AT_DOS, AT_AMIGA, AT_ATARI };
enum { RT_SOUND, RT_MUSIC, RT_BITMAP, RT_PALETTE, RT_BYTECODE, RT_SHAPE, RT_BANK };
enum { ST_NULL, ST_LOADED, ST_TOLOAD };
enum { COL_ALPHA = 0x10, COL_PAGE = 0x11 };
enum
{
    V_RANDOM_SEED = 0x3C, V_SCREEN_NUM = 0x67, V_LAST_KEYCHAR = 0xDA, V_HERO_POS_UP_DOWN = 0xE5, V_MUSIC_SYNC = 0xF4,
    V_SCROLL_Y = 0xF9, V_HERO_ACTION = 0xFA, V_HERO_POS_JUMP_DOWN = 0xFB, V_HERO_POS_LEFT_RIGHT = 0xFC,
    V_HERO_POS_MASK = 0xFD, V_HERO_ACTION_POS_MASK = 0xFE, V_PAUSE_SLICES = 0xFF
};
#define PART_PROTECTION 16000
#define PART_INTRO      16001
#define PART_WATER      16002
#define PART_PASSWORD   16008
#define PAULA_FREQ      7159092

static bool       aweOn, aweOk, aweBegin, aweHalt;
static const char *aweErr;
static t_Z80CPU  *aweCpu;
static uint32_t   aweFrames;
static char       aweFolder[MAX_IC_FILENAME_LEN];
static uint8_t    aweType;
static const t_AweStr *aweStrings;

static void aweLog(const char *text)
{
    debugf("NabuAwe: %s\r\n", text);
#ifdef NABU_HOST
    extern void NabuHost_Log(const char *text);
    NabuHost_Log(text);
#endif
}

static void aweFail(const char *why)
{
    if (!aweHalt)
    {
        aweHalt = true;
        aweErr  = why;
        aweLog(why);
    }
}

static inline uint16_t be16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static inline uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

bool NabuAwe_IsGame(const char *name)
{
    const char *slash = strrchr(name, '/');
    const char *base  = slash != NULL ? slash + 1 : name;
    return strcasecmp(base, "BANK01") == 0 || strcasecmp(base, "MEMLIST.BIN") == 0;
}

// ---------------------------------------------------------------------------
// The SD card. Only Core 0 may use it: a job for it, and wait.
// ---------------------------------------------------------------------------
enum { AJ_READ, AJ_SIZE };
typedef struct
{
    uint8_t   op;
    bool      ok;
    char      path[MAX_IC_FILENAME_LEN];
    uint32_t  at, len;
    uint8_t  *buf;
    int       got;
    uint32_t  id;
} t_AweJob;
static t_AweJob aweJob;

static void aweJobRun(void *ctx)
{
    t_AweJob *j = ctx;
    bool      dir = false;
    switch (j->op)
    {
    case AJ_READ:
        j->got = ESP_readFileAt(j->path, j->at, j->buf, j->len);
        j->ok  = j->got >= 0;
        break;
    case AJ_SIZE:
        j->ok = ESP_fileSize(j->path, &j->len, &dir) && !dir;
        break;
    }
    __dmb();
}

static AWE_HOT bool aweJobDo(void)
{
    t_Z80CPU *cpu = aweCpu;
    for (int tries = 0; tries < 3; tries++)
    {
        t_CoreMsg msg;
        memset(&msg, 0, sizeof(msg));
        msg.type      = MSG_CORE0_JOB;
        msg.context   = &aweJob;
        msg.requestId = ++aweJob.id;
        msg.jobOp.fn  = aweJobRun;
        msg.jobOp.ctx = &aweJob;
        aweJob.ok     = false;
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
            if (msg.context == &aweJob && msg.requestId == aweJob.id)
            {
                __dmb();
                return aweJob.ok;
            }
        }
    }
    return false;
}

// A file of the game's: its size, or -1.
static int32_t aweFileSize(const char *name)
{
    snprintf(aweJob.path, sizeof(aweJob.path), "%s/%s", aweFolder, name);
    aweJob.op = AJ_SIZE;
    return aweJobDo() ? (int32_t)aweJob.len : -1;
}

static AWE_HOT bool aweFileRead(const char *name, uint32_t at, uint8_t *buf, uint32_t len)
{
    snprintf(aweJob.path, sizeof(aweJob.path), "%s/%s", aweFolder, name);
    aweJob.op  = AJ_READ;
    aweJob.at  = at;
    aweJob.len = len;
    aweJob.buf = buf;
    aweJob.got = 0;
    return aweJobDo() && (uint32_t)aweJob.got == len;
}

// ---------------------------------------------------------------------------
// The resources: where each is in which bank, packed by ByteKiller.
// ---------------------------------------------------------------------------
typedef struct
{
    uint8_t   status, type, rank, bank;
    uint32_t  pos, packed, unpacked;
    uint8_t  *buf;
} t_AweMem;
static t_AweMem   aweMem[AWE_ENTRIES];
static int        aweNum;
static uint8_t   *aweBlock, *aweScriptBak, *aweScriptCur, *aweVidCur;
static uint8_t   *segPal, *segCode, *segVid1, *segVid2;
static bool       useSegVid2;
static uint16_t   curPart, nextPart;
static int        nextPos = -1;                         // Where in it: variable 0, as its access codes have it. -1: as it is.

typedef struct { int size; uint32_t crc, bits; uint8_t *dst; const uint8_t *src; } t_AweUnpack;

static AWE_HOT bool upBit(t_AweUnpack *u)
{
    bool carry = (u->bits & 1) != 0;
    u->bits >>= 1;
    if (u->bits == 0)
    {
        u->bits = be32(u->src);
        u->src -= 4;
        u->crc ^= u->bits;
        carry   = (u->bits & 1) != 0;
        u->bits = (1u << 31) | (u->bits >> 1);
    }
    return carry;
}

static AWE_HOT int upBits(t_AweUnpack *u, int count)
{
    int bits = 0;
    for (int i = 0; i < count; i++)
        bits = (bits << 1) | (upBit(u) ? 1 : 0);
    return bits;
}

static AWE_HOT void upLiteral(t_AweUnpack *u, int bitsCount, int len)
{
    int count = upBits(u, bitsCount) + len + 1;
    u->size -= count;
    if (u->size < 0)
    {
        count  += u->size;
        u->size = 0;
    }
    for (int i = 0; i < count; i++)
        *(u->dst - i) = (uint8_t)upBits(u, 8);
    u->dst -= count;
}

static AWE_HOT void upReference(t_AweUnpack *u, int bitsCount, int count)
{
    u->size -= count;
    if (u->size < 0)
    {
        count  += u->size;
        u->size = 0;
    }
    int offset = upBits(u, bitsCount);
    for (int i = 0; i < count; i++)
        *(u->dst - i) = *(u->dst - i + offset);
    u->dst -= count;
}

// In place: it is unpacked from the end, after what it is read from.
static AWE_HOT bool aweUnpack(uint8_t *dst, int dstSize, const uint8_t *src, int srcSize)
{
    t_AweUnpack u;
    if (srcSize < 12)
        return false;
    u.src  = src + srcSize - 4;
    u.size = (int)be32(u.src);
    u.src -= 4;
    if (u.size > dstSize || u.size <= 0)
        return false;
    u.dst  = dst + u.size - 1;
    u.crc  = be32(u.src);
    u.src -= 4;
    u.bits = be32(u.src);
    u.src -= 4;
    u.crc ^= u.bits;
    do
    {
        if (u.src < src - 4)
            return false;
        if (!upBit(&u))
        {
            if (!upBit(&u))
                upLiteral(&u, 3, 0);
            else
                upReference(&u, 8, 2);
        }
        else
        {
            switch (upBits(&u, 2))
            {
            case 3: upLiteral(&u, 8, 8); break;
            case 2: upReference(&u, 12, upBits(&u, 8) + 1); break;
            case 1: upReference(&u, 10, 4); break;
            default: upReference(&u, 9, 3); break;
            }
        }
    } while (u.size > 0);
    return u.crc == 0;
}

static AWE_HOT bool aweReadBank(const t_AweMem *me, uint8_t *dst)
{
    char name[12];
    snprintf(name, sizeof(name), "BANK%02X", me->bank);
    if (!aweFileRead(name, me->pos, dst, me->packed))
        return false;
    if (me->packed != me->unpacked)
        return aweUnpack(dst, (int)me->unpacked, dst, (int)me->packed);
    return true;
}

static void vidCopyBitmap(const uint8_t *src);

static AWE_HOT void resLoad(void)
{
    for (;;)
    {
        t_AweMem *me = NULL;
        uint8_t   maxNum = 0;
        for (int i = 0; i < aweNum; i++)
        {
            t_AweMem *it = &aweMem[i];
            if (it->status == ST_TOLOAD && maxNum <= it->rank)
            {
                maxNum = it->rank;
                me     = it;
            }
        }
        if (me == NULL)
            return;
        uint8_t *mem = me->type == RT_BITMAP ? aweVidCur : aweScriptCur;
        if (me->type != RT_BITMAP && me->unpacked > (uint32_t)(aweVidCur - aweScriptCur))
        {
            aweLog("not enough memory for a resource");
            me->status = ST_NULL;
            continue;
        }
        if (me->bank == 0)
        {
            me->status = ST_NULL;
            continue;
        }
        if (!aweReadBank(me, mem))
        {
            static char text[48];
            snprintf(text, sizeof(text), "cannot read resource %d (bank %02X)", (int)(me - aweMem), me->bank);
            aweFail(text);
            me->status = ST_NULL;
            return;
        }
        if (me->type == RT_BITMAP)
        {
            vidCopyBitmap(aweVidCur);
            me->status = ST_NULL;
        }
        else
        {
            me->buf       = mem;
            me->status    = ST_LOADED;
            aweScriptCur += me->unpacked;
        }
    }
}

static AWE_HOT void resInvalidateRes(void)
{
    for (int i = 0; i < aweNum; i++)
        if (aweMem[i].type <= 2 || aweMem[i].type > 6)
            aweMem[i].status = ST_NULL;
    aweScriptCur = aweScriptBak;
}

static AWE_HOT void resInvalidateAll(void)
{
    for (int i = 0; i < aweNum; i++)
        aweMem[i].status = ST_NULL;
    aweScriptCur = aweBlock;
}

static const uint8_t awePartRes[10][4] = {
    { 0x14, 0x15, 0x16, 0x00 }, { 0x17, 0x18, 0x19, 0x00 }, { 0x1A, 0x1B, 0x1C, 0x11 }, { 0x1D, 0x1E, 0x1F, 0x11 },
    { 0x20, 0x21, 0x22, 0x11 }, { 0x23, 0x24, 0x25, 0x00 }, { 0x26, 0x27, 0x28, 0x11 }, { 0x29, 0x2A, 0x2B, 0x11 },
    { 0x7D, 0x7E, 0x7F, 0x00 }, { 0x7D, 0x7E, 0x7F, 0x00 }
};

static uint8_t vidCurrentPal;

static AWE_HOT void resSetupPart(int part)
{
    if (part != curPart)
    {
        if (part < 16000 || part > 16009)
        {
            aweFail("invalid part");
            return;
        }
        const uint8_t *r = awePartRes[part - 16000];
        resInvalidateAll();
        aweMem[r[0]].status = ST_TOLOAD;
        aweMem[r[1]].status = ST_TOLOAD;
        aweMem[r[2]].status = ST_TOLOAD;
        if (r[3] != 0)
            aweMem[r[3]].status = ST_TOLOAD;
        resLoad();
        segPal  = aweMem[r[0]].buf;
        segCode = aweMem[r[1]].buf;
        segVid1 = aweMem[r[2]].buf;
        if (r[3] != 0)
            segVid2 = aweMem[r[3]].buf;
        curPart = (uint16_t)part;
        if (segPal == NULL || segCode == NULL || segVid1 == NULL)
            aweFail("a part's resources are missing");
    }
    aweScriptBak = aweScriptCur;
}

static AWE_HOT void resUpdate(uint16_t num)
{
    if (num > 16000)
    {
        nextPart = num;
        return;
    }
    if (num >= aweNum)
        return;
    if (aweMem[num].status == ST_NULL)
    {
        aweMem[num].status = ST_TOLOAD;
        resLoad();
    }
}

// The list: MEMLIST.BIN on a PC; the Amiga's and the Atari's are in their programs (NabuAweData.inl), which
// one by BANK01's size.
static bool resEntries(void)
{
    memset(aweMem, 0, sizeof(aweMem));
    int32_t list = aweFileSize("MEMLIST.BIN");
    if (list > 0)
    {
        if (list > AWE_ENTRIES * 20 + 20)
            list = AWE_ENTRIES * 20 + 20;
        uint8_t *buf = aweBlock;
        if (!aweFileRead("MEMLIST.BIN", 0, buf, (uint32_t)list))
            return false;
        aweType = AT_DOS;
        for (aweNum = 0; aweNum < AWE_ENTRIES && (aweNum + 1) * 20 <= list; aweNum++)
        {
            const uint8_t *p = buf + aweNum * 20;
            if (p[0] == 0xFF)
                break;
            t_AweMem *m = &aweMem[aweNum];
            m->status   = ST_NULL;
            m->type     = p[1];
            m->rank     = p[6];
            m->bank     = p[7];
            m->pos      = be32(p + 8);
            m->packed   = be32(p + 12);
            m->unpacked = be32(p + 16);
        }
        aweStrings = aweStrEng;
        return aweNum > 0x7F;
    }
    int32_t size = aweFileSize("BANK01");
    const t_AweAmigaEntry *e = size == 244674 ? aweListAmigaFr : size == 244868 ? aweListAmigaEn : size == 227142 ? aweListAtariEn : NULL;
    if (e == NULL)
        return false;
    aweType    = e == aweListAtariEn ? AT_ATARI : AT_AMIGA;
    aweStrings = e == aweListAmigaFr ? aweStrFr : aweStrEng;
    aweNum     = AWE_ENTRIES;
    for (int i = 0; i < AWE_ENTRIES; i++)
    {
        aweMem[i].type     = e[i].type;
        aweMem[i].bank     = e[i].bank;
        aweMem[i].pos      = e[i].offset;
        aweMem[i].packed   = e[i].packed;
        aweMem[i].unpacked = e[i].unpacked;
    }
    return true;
}

// ---------------------------------------------------------------------------
// The pictures: four 320x200 pages, a byte a pixel, and polygons drawn on them.
// ---------------------------------------------------------------------------
typedef struct { int16_t x, y; } t_AwePt;
typedef struct { uint8_t n; t_AwePt v[70]; } t_AweQuad;

static uint8_t       *awePage[4];
static uint8_t       *aweDraw;
static uint8_t        vidBuf[3];
static uint8_t        vidNextPal;
static uint8_t       *pData, *dataBuf;
static uint16_t       awePal[16];
static int            aweShown = -1;                    // The page shown, -1: none yet.

static AWE_HOT uint8_t vidPage(uint8_t page)
{
    if (page <= 3)
        return page;
    if (page == 0xFF)
        return vidBuf[2];
    if (page == 0xFE)
        return vidBuf[1];
    return 0;
}

static AWE_HOT void vidSetWork(uint8_t page)
{
    vidBuf[0] = vidPage(page);
}

static AWE_HOT void lineN(int16_t x1, int16_t x2, int16_t y, uint8_t color)
{
    int16_t xmax = x1 > x2 ? x1 : x2, xmin = x1 < x2 ? x1 : x2;
    memset(aweDraw + y * AWE_W + xmin, color, (size_t)(xmax - xmin + 1));
}

static AWE_HOT void lineT(int16_t x1, int16_t x2, int16_t y, uint8_t color)
{
    int16_t  xmax = x1 > x2 ? x1 : x2, xmin = x1 < x2 ? x1 : x2;
    uint8_t *p = aweDraw + y * AWE_W + xmin;
    (void)color;
    for (int i = 0; i <= xmax - xmin; i++)
        p[i] |= 8;
}

static AWE_HOT void lineP(int16_t x1, int16_t x2, int16_t y, uint8_t color)
{
    (void)color;
    if (aweDraw == awePage[0])
        return;
    int16_t xmax = x1 > x2 ? x1 : x2, xmin = x1 < x2 ? x1 : x2;
    int     off = y * AWE_W + xmin;
    memcpy(aweDraw + off, awePage[0] + off, (size_t)(xmax - xmin + 1));
}

static AWE_HOT uint32_t calcStep(const t_AwePt *p1, const t_AwePt *p2, uint16_t *dy)
{
    *dy = (uint16_t)(p2->y - p1->y);
    uint16_t delta = *dy <= 1 ? 1 : *dy;
    return (uint32_t)((p2->x - p1->x) * (0x4000 / delta)) << 2;
}

static AWE_HOT void drawPolygon(uint8_t color, const t_AweQuad *qs)
{
    int     i = 0, j = qs->n - 1;
    int16_t x2 = qs->v[i].x, x1 = qs->v[j].x;
    int16_t hliney = qs->v[i].y < qs->v[j].y ? qs->v[i].y : qs->v[j].y;
    void (*pdl)(int16_t, int16_t, int16_t, uint8_t) = color == COL_PAGE ? lineP : color == COL_ALPHA ? lineT : lineN;
    uint32_t cpt1 = (uint32_t)x1 << 16, cpt2 = (uint32_t)x2 << 16;
    int      numVertices = qs->n;

    i++;
    j--;
    for (;;)
    {
        numVertices -= 2;
        if (numVertices <= 0)
            return;
        uint16_t h;
        uint32_t step1 = calcStep(&qs->v[j + 1], &qs->v[j], &h);
        uint32_t step2 = calcStep(&qs->v[i - 1], &qs->v[i], &h);
        i++;
        j--;
        cpt1 = (cpt1 & 0xFFFF0000) | 0x7FFF;
        cpt2 = (cpt2 & 0xFFFF0000) | 0x8000;
        if (h == 0)
        {
            cpt1 += step1;
            cpt2 += step2;
        }
        else
        {
            while (h--)
            {
                if (hliney >= 0)
                {
                    x1 = (int16_t)(cpt1 >> 16);
                    x2 = (int16_t)(cpt2 >> 16);
                    if (x1 < AWE_W && x2 >= 0)
                    {
                        if (x1 < 0)
                            x1 = 0;
                        if (x2 >= AWE_W)
                            x2 = AWE_W - 1;
                        pdl(x1, x2, hliney, color);
                    }
                }
                cpt1 += step1;
                cpt2 += step2;
                if (++hliney >= AWE_H)
                    return;
            }
        }
    }
}

static AWE_HOT void drawPoint(int16_t x, int16_t y, uint8_t color)
{
    if (x < 0 || x >= AWE_W || y < 0 || y >= AWE_H)
        return;
    int off = y * AWE_W + x;
    if (color == COL_ALPHA)
        aweDraw[off] |= 8;
    else if (color == COL_PAGE)
        aweDraw[off] = awePage[0][off];
    else
        aweDraw[off] = color;
}

static AWE_HOT void fillPolygon(uint16_t color, uint16_t zoom, const t_AwePt *pt)
{
    const uint8_t *p = pData;
    uint16_t bbw = (uint16_t)((*p++) * zoom / 64), bbh = (uint16_t)((*p++) * zoom / 64);
    int16_t  x1 = (int16_t)(pt->x - bbw / 2), x2 = (int16_t)(pt->x + bbw / 2);
    int16_t  y1 = (int16_t)(pt->y - bbh / 2), y2 = (int16_t)(pt->y + bbh / 2);
    if (x1 > 319 || x2 < 0 || y1 > 199 || y2 < 0)
        return;
    static t_AweQuad qs;
    qs.n = *p++;
    if ((qs.n & 1) != 0 || qs.n >= 70)
        return;
    for (int i = 0; i < qs.n; i++)
    {
        qs.v[i].x = (int16_t)(x1 + (*p++) * zoom / 64);
        qs.v[i].y = (int16_t)(y1 + (*p++) * zoom / 64);
    }
    aweDraw = awePage[vidBuf[0]];
    if (qs.n == 4 && bbw == 0 && bbh <= 1)
        drawPoint(pt->x, pt->y, (uint8_t)color);
    else
        drawPolygon((uint8_t)color, &qs);
}

static AWE_HOT void drawShape(uint8_t color, uint16_t zoom, const t_AwePt *pt, int depth);

static AWE_HOT void drawShapeParts(uint16_t zoom, const t_AwePt *pgc, int depth)
{
    t_AwePt pt;
    pt.x = (int16_t)(pgc->x - (*pData++) * zoom / 64);
    pt.y = (int16_t)(pgc->y - (*pData++) * zoom / 64);
    int16_t n = *pData++;
    for (; n >= 0; n--)
    {
        uint16_t offset = be16(pData);
        pData += 2;
        t_AwePt po = pt;
        po.x = (int16_t)(po.x + (*pData++) * zoom / 64);
        po.y = (int16_t)(po.y + (*pData++) * zoom / 64);
        uint16_t color = 0xFF;
        if (offset & 0x8000)
        {
            color = *pData++;
            pData++;
            color &= 0x7F;
        }
        offset = (uint16_t)(offset << 1);
        uint8_t *bak = pData;
        pData = dataBuf + offset;
        drawShape((uint8_t)color, zoom, &po, depth + 1);
        pData = bak;
    }
}

static AWE_HOT void drawShape(uint8_t color, uint16_t zoom, const t_AwePt *pt, int depth)
{
    uint8_t i = *pData++;
    if (depth > 16)
        return;
    if (i >= 0xC0)
    {
        if (color & 0x80)
            color = i & 0x3F;
        fillPolygon(color, zoom, pt);
    }
    else if ((i & 0x3F) == 2)
        drawShapeParts(zoom, pt, depth);
}

static AWE_HOT const char *findString(const t_AweStr *t, int id)
{
    for (; t->id != 0xFFFF; t++)
        if (t->id == id)
            return t->str;
    return NULL;
}

static AWE_HOT void drawChar(uint8_t c, uint16_t x, uint16_t y, uint8_t color)
{
    if (x > AWE_W - 8 || y > AWE_H - 8 || c < 0x20 || c >= 0x20 + sizeof(aweFont) / 8)
        return;
    const uint8_t *ft = aweFont + (c - 0x20) * 8;
    uint8_t       *d = awePage[vidBuf[0]] + x + y * AWE_W;
    for (int j = 0; j < 8; j++)
        for (int i = 0; i < 8; i++)
            if (ft[j] & (1 << (7 - i)))
                d[j * AWE_W + i] = color;
}

static AWE_HOT void vidDrawString(uint8_t color, uint16_t x, uint16_t y, uint16_t id)
{
    const char *str = NULL;
    if (aweType != AT_DOS)
        str = findString(aweStrCodes, id);
    if (str == NULL)
        str = findString(aweStrings, id);
    if (str == NULL)
        return;
    uint16_t xx = x;
    for (; *str; str++)
    {
        if (*str == '\n' || *str == '\r')
        {
            y = (uint16_t)(y + 8);
            x = xx;
        }
        else
        {
            drawChar((uint8_t)*str, (uint16_t)(x * 8), y, color);
            x++;
        }
    }
}

static AWE_HOT void vidFillPage(uint8_t page, uint8_t color)
{
    memset(awePage[vidPage(page)], color, AWE_W * AWE_H);
}

static AWE_HOT void vidCopyPage(uint8_t src, uint8_t dst, int16_t vscroll)
{
    if (src >= 0xFE || ((src &= (uint8_t)~0x40) & 0x80) == 0)
    {
        uint8_t d = vidPage(dst), s = vidPage(src);
        if (d != s)
            memcpy(awePage[d], awePage[s], AWE_W * AWE_H);
        return;
    }
    uint8_t sl = vidPage(src & 3), dl = vidPage(dst);
    if (sl != dl && vscroll >= -199 && vscroll <= 199)
    {
        if (vscroll < 0)
            memcpy(awePage[dl], awePage[sl] - vscroll * AWE_W, (size_t)((AWE_H + vscroll) * AWE_W));
        else
            memcpy(awePage[dl] + vscroll * AWE_W, awePage[sl], (size_t)((AWE_H - vscroll) * AWE_W));
    }
}

// Four planes (an Amiga's, and the PC's are the same); the Atari's words interleaved. To page 0.
static AWE_HOT void vidCopyBitmap(const uint8_t *src)
{
    uint8_t *dst = awePage[0];
    if (aweType == AT_ATARI)
    {
        for (int y = 0; y < AWE_H; y++)
            for (int x = 0; x < AWE_W; x += 16)
            {
                for (int b = 0; b < 16; b++)
                {
                    int     mask = 1 << (15 - b);
                    uint8_t c = 0;
                    for (int p = 0; p < 4; p++)
                        if (be16(src + p * 2) & mask)
                            c |= (uint8_t)(1 << p);
                    *dst++ = c;
                }
                src += 8;
            }
        return;
    }
    const int plane = AWE_H * AWE_W / 8;
    for (int i = 0; i < plane; i++, src++)
        for (int b = 0; b < 8; b++)
        {
            int     mask = 1 << (7 - b);
            uint8_t c = 0;
            for (int p = 0; p < 4; p++)
                if (src[p * plane] & mask)
                    c |= (uint8_t)(1 << p);
            *dst++ = c;
        }
}

static AWE_HOT void vidChangePal(uint8_t num)
{
    if (num >= 32 || num == vidCurrentPal || segPal == NULL)
        return;
    const uint8_t *p = segPal + num * 32;
    for (int i = 0; i < 16; i++)
        awePal[i] = be16(p + i * 2) & 0x0FFF;
    vidCurrentPal = num;
}

static AWE_HOT void vidShow(uint8_t page)
{
    bool changed = false;
    for (int i = 0; i < 16; i++)
        if (picRgb[i] != awePal[i])
        {
            picRgb[i] = awePal[i];
            changed   = true;
        }
    if (changed)
        picRgbNew = true;
    // Five columns to four: the fourth and fifth make one, the fifth if the fourth only goes on from the third (so
    // that a line a pixel wide, as the letters' are, is not lost).
    const uint8_t *src = awePage[page];
    for (int y = 0; y < AWE_H; y++, src += AWE_W)
    {
        uint8_t       *row = picBuf[AWE_TOP + y];
        const uint8_t *s = src;
        for (int x = 0; x < 256; x += 4, s += 5)
        {
            row[x]     = s[0] & 15;
            row[x + 1] = s[1] & 15;
            row[x + 2] = s[2] & 15;
            row[x + 3] = (s[3] == s[2] ? s[4] : s[3]) & 15;
        }
    }
    aweShown = page;
}

static AWE_HOT void vidUpdateDisplay(uint8_t page)
{
    if (page != 0xFE)
    {
        if (page == 0xFF)
        {
            uint8_t t = vidBuf[1];
            vidBuf[1] = vidBuf[2];
            vidBuf[2] = t;
        }
        else
            vidBuf[1] = vidPage(page);
    }
    if (vidNextPal != 0xFF)
    {
        vidChangePal(vidNextPal);
        vidNextPal = 0xFF;
    }
    vidShow(vidBuf[1]);
}

// ---------------------------------------------------------------------------
// Sound: the effects' samples, mixed by an interrupt (in MAME, a line) into channel C's volume.
// ---------------------------------------------------------------------------
typedef struct
{
    const uint8_t *data;                                // Signed 8-bit.
    uint32_t       len, loopPos, loopLen;               // Bytes.
    uint32_t       pos, inc;                            // 16.16.
    uint8_t        vol;                                 // 0-63.
} t_AweChan;
static t_AweChan          aweChan[4];
static volatile bool      awePcmOn;
static uint8_t            awePcmLvl[256];
static uint32_t           aweRate;                      // Of the mixing.

static AWE_HOT uint8_t awePcmNext(void)
{
    int  s = 0;
    bool any = false;
    for (int c = 0; c < 4; c++)
    {
        t_AweChan *ch = &aweChan[c];
        if (ch->data == NULL)
            continue;
        uint32_t p = ch->pos >> 16;
        if (p >= ch->len)
        {
            if (ch->loopLen == 0)
            {
                ch->data = NULL;
                continue;
            }
            p       = ch->loopPos + (p - ch->len) % ch->loopLen;
            ch->pos = (p << 16) | (ch->pos & 0xFFFF);
            ch->len = ch->loopPos + ch->loopLen;
        }
        s += (int8_t)ch->data[p] * ch->vol / 64;
        ch->pos += ch->inc;
        any = true;
    }
    if (!any)
        awePcmOn = false;
    s += 128;
    return awePcmLvl[s < 0 ? 0 : s > 255 ? 255 : s];
}

static void __func_in_RAM(awePcmEnd)(void)
{
    awePcmOn = false;
    Z80CPU_writePhysicalIO(aweCpu, NABU_IO_PSG_ADDR, 8 + AWE_PCM_CH);
    Z80CPU_writePhysicalIO(aweCpu, NABU_IO_PSG_DATA, 0);
}

#ifndef NABU_HOST
#define AWE_PCM_ALARM   1
#define AWE_PCM_RATE    8000
static uint32_t awePcmNextT;
static bool     awePcmIrq;

static void __func_in_RAM(awePcmIsr)(void)
{
    timer1_hw->intr = 1u << AWE_PCM_ALARM;
    if (!awePcmOn)
        return;
    uint8_t l = awePcmNext();
    if (!awePcmOn)
    {
        awePcmEnd();
        return;
    }
    Z80CPU_writePhysicalIO(aweCpu, NABU_IO_PSG_ADDR, 8 + AWE_PCM_CH);
    Z80CPU_writePhysicalIO(aweCpu, NABU_IO_PSG_DATA, l);
    awePcmNextT += 1000000 / AWE_PCM_RATE;
    if ((int32_t)(awePcmNextT - timer1_hw->timerawl) < 3)  // Late (a long transfer): on from now.
        awePcmNextT = timer1_hw->timerawl + 3;
    timer1_hw->alarm[AWE_PCM_ALARM] = awePcmNextT;
}
#else
static void awePcmPump(void)                            // A line: 15720 a second.
{
    if (!awePcmOn)
        return;
    uint8_t l = awePcmNext();
    if (!awePcmOn)
    {
        awePcmEnd();
        return;
    }
    Z80CPU_writePhysicalIO(aweCpu, NABU_IO_PSG_ADDR, 8 + AWE_PCM_CH);
    Z80CPU_writePhysicalIO(aweCpu, NABU_IO_PSG_DATA, l);
}
#endif

static AWE_HOT void aweSoundStop(int c)
{
#ifndef NABU_HOST
    uint32_t irq = save_and_disable_interrupts();
#endif
    aweChan[c].data = NULL;
#ifndef NABU_HOST
    restore_interrupts(irq);
#endif
}

static AWE_HOT void aweSoundStopAll(void)
{
    for (int c = 0; c < 4; c++)
        aweSoundStop(c);
}

static AWE_HOT void aweSoundPlay(int c, const uint8_t *buf, uint32_t size, int freq, uint8_t vol)
{
    if (size <= 8)
        return;
    uint32_t len = (uint32_t)be16(buf) * 2, loopLen = (uint32_t)be16(buf + 2) * 2;
    if (len == 0 || len > size - 8)
        len = size - 8;
    if (len + loopLen > size - 8)
        loopLen = len < size - 8 ? size - 8 - len : 0;
    bool start = !awePcmOn;
#ifndef NABU_HOST
    uint32_t irq = save_and_disable_interrupts();
#endif
    t_AweChan *ch = &aweChan[c];
    ch->data    = buf + 8;
    ch->len     = len;
    ch->loopPos = len;
    ch->loopLen = loopLen;
    ch->pos     = 0;
    ch->inc     = (uint32_t)(((uint64_t)freq << 16) / aweRate);
    ch->vol     = vol;
    awePcmOn    = true;
#ifndef NABU_HOST
    restore_interrupts(irq);
#endif
    if (!start)
        return;
    NabuConsole_PsgForget(8 + AWE_PCM_CH);
    NabuConsole_PsgForget(7);
#ifndef NABU_HOST
    if (!awePcmIrq)                                     // Here, on Core 1: its interrupt.
    {
        irq_set_exclusive_handler(TIMER1_IRQ_1, awePcmIsr);
        irq_set_enabled(TIMER1_IRQ_1, true);
        awePcmIrq = true;
    }
    hw_set_bits(&timer1_hw->inte, 1u << AWE_PCM_ALARM);
    awePcmNextT = timer1_hw->timerawl + 20;
    timer1_hw->alarm[AWE_PCM_ALARM] = awePcmNextT;
#endif
}

// ---------------------------------------------------------------------------
// The music: modules of four channels of samples, a note a channel a tick. Its notes go to the AY as tones.
// ---------------------------------------------------------------------------
typedef struct { const uint8_t *data; uint16_t volume; } t_AweIns;
typedef struct
{
    const uint8_t *ins;                                 // The instrument's sample (its header), NULL: silent.
    uint16_t       period;                              // The Amiga's, of the note.
    uint8_t        volume;
    uint32_t       started, until;                      // Frames: its start, its end (0: it loops).
} t_AweVoice;
typedef struct { const uint8_t *data; float cycle; bool noise; } t_AweInfo;

static const uint8_t *modData, *modOrder;
static uint16_t       modPos, modDelay;
static uint8_t        modCur, modNum;
static bool           modPlaying;
static t_AweIns       modIns[15];
static t_AweVoice     aweVoice[4];
static uint32_t       modAcc;                           // Microseconds toward the next tick.
static t_AweInfo      aweInfo[24];
static int            aweInfoNext;
static int16_t        aweVars[256];

static AWE_HOT void musLoad(uint16_t res, uint16_t delay, uint8_t pos)
{
    if (res >= aweNum)
        return;
    t_AweMem *me = &aweMem[res];
    if (me->status != ST_LOADED || me->type != RT_MUSIC)
        return;
    const uint8_t *p = me->buf;
    modCur   = pos;
    modNum   = p[0x3F];
    modOrder = p + 0x40;
    modDelay = delay == 0 ? be16(p) : delay;
    modData  = p + 0xC0;
    p += 2;
    for (int i = 0; i < 15; i++, p += 4)
    {
        uint16_t r = be16(p);
        modIns[i].data   = NULL;
        modIns[i].volume = 0;
        if (r != 0 && r < aweNum && aweMem[r].status == ST_LOADED && aweMem[r].type == RT_SOUND)
        {
            modIns[i].data   = aweMem[r].buf;
            modIns[i].volume = be16(p + 2);
        }
    }
    modPos     = 0;
    modAcc     = 0;
    modPlaying = true;
    memset(aweVoice, 0, sizeof(aweVoice));
}

static AWE_HOT void musPattern(int c, const uint8_t *data)
{
    uint16_t note1 = be16(data), note2 = be16(data + 2);
    const uint8_t *ins = NULL;
    int            vol = 0;
    if (note1 == 0xFFFD)
    {
        aweVars[V_MUSIC_SYNC] = (int16_t)note2;
        return;
    }
    int s = (note2 & 0xF000) >> 12;
    if (s != 0 && modIns[s - 1].data != NULL)
    {
        ins = modIns[s - 1].data;
        vol = modIns[s - 1].volume;
        int effect = (note2 & 0x0F00) >> 8;
        if (effect == 5)
            vol = vol + (note2 & 0xFF) > 0x3F ? 0x3F : vol + (note2 & 0xFF);
        else if (effect == 6)
            vol = vol - (note2 & 0xFF) < 0 ? 0 : vol - (note2 & 0xFF);
        aweVoice[c].volume = (uint8_t)vol;
    }
    if (note1 == 0xFFFE)
        aweVoice[c].ins = NULL;
    else if (note1 >= 0x37 && note1 < 0x1000 && ins != NULL)
    {
        t_AweVoice *v = &aweVoice[c];
        uint32_t    len = (uint32_t)be16(ins) * 2, loop = (uint32_t)be16(ins + 2) * 2;
        uint32_t    rate = PAULA_FREQ / (note1 * 2);
        v->ins     = ins;
        v->period  = note1;
        v->volume  = (uint8_t)vol;
        v->started = aweFrames;
        v->until   = loop != 0 ? 0 : aweFrames + 1 + (uint32_t)((uint64_t)len * 60 / (rate ? rate : 1));
    }
}

static AWE_HOT void musTick(void)
{
    if (modOrder == NULL || modCur >= 0x80)
    {
        modPlaying = false;
        return;
    }
    const uint8_t *pat = modData + modPos + modOrder[modCur] * 1024;
    for (int c = 0; c < 4; c++, pat += 4)
        musPattern(c, pat);
    modPos = (uint16_t)(modPos + 16);
    if (modPos >= 1024)
    {
        modPos = 0;
        if (++modCur == modNum)
            modPlaying = false;
    }
}

// A frame's worth of ticks: a tick is delay * 60 / PAULA_FREQ seconds.
static AWE_HOT void musFrame(void)
{
    if (!modPlaying || modDelay == 0)
        return;
    uint32_t tick = (uint32_t)((uint64_t)modDelay * 60 * 1000000 / PAULA_FREQ);
    if (tick < 1000)
        tick = 1000;
    modAcc += 16667;
    for (int n = 0; modAcc >= tick && n < 32 && modPlaying; n++)
    {
        modAcc -= tick;
        musTick();
    }
}

// An instrument's cycle, in samples, from its loop (or from after its attack if it has none); noise if it has none.
static AWE_HOT t_AweInfo *aweInfoFind(const uint8_t *ins)
{
    for (int i = 0; i < (int)(sizeof(aweInfo) / sizeof(aweInfo[0])); i++)
        if (aweInfo[i].data == ins)
            return &aweInfo[i];
    t_AweInfo *f = &aweInfo[aweInfoNext];
    aweInfoNext = (aweInfoNext + 1) % (int)(sizeof(aweInfo) / sizeof(aweInfo[0]));
    f->data  = ins;
    f->cycle = 0;
    f->noise = true;

    static int8_t buf[1024];
    uint32_t len = (uint32_t)be16(ins) * 2, loop = (uint32_t)be16(ins + 2) * 2;
    const int8_t *s = (const int8_t *)ins + 8;
    int n = 0;
    if (loop >= 16)
        for (n = 0; n < 1024; n++)
            buf[n] = s[len + (uint32_t)n % loop];
    else
    {
        uint32_t from = len / 8;
        for (n = 0; n < 1024 && from + (uint32_t)n < len; n++)
            buf[n] = s[from + (uint32_t)n];
    }
    if (n < 64)
        return f;
    int     maxLag = n / 2 > 400 ? 400 : n / 2;
    int64_t e0 = 0;
    for (int k = 0; k < n - maxLag; k++)
        e0 += buf[k] * buf[k];
    if (e0 == 0)
        return f;
    static float r[401];
    float best = 0;
    for (int lag = 4; lag <= maxLag; lag++)
    {
        int64_t c = 0, e1 = 0;
        for (int k = 0; k < n - maxLag; k++)
        {
            c  += buf[k] * buf[k + lag];
            e1 += buf[k + lag] * buf[k + lag];
        }
        r[lag] = e1 > 0 ? (float)c / sqrtf((float)e0 * (float)e1) : 0;
        if (r[lag] > best)
            best = r[lag];
    }
    if (best < 0.5f)
        return f;
    for (int lag = 5; lag < maxLag; lag++)
        if (r[lag] >= 0.85f * best && r[lag] >= r[lag - 1] && r[lag] >= r[lag + 1])
        {
            float a = r[lag - 1], b = r[lag], c = r[lag + 1], d = a - 2 * b + c;
            f->cycle = (float)lag + (d != 0 ? 0.5f * (a - c) / d : 0);
            f->noise = false;
            break;
        }
    return f;
}

static int8_t aweHad[3] = { -1, -1, -1 };

// The AY, a frame: the loudest notes as tones (on A and B, on C too if no effect is playing), a drum as noise.
static AWE_HOT void aweSound(void)
{
    int     chans = awePcmOn ? 2 : 3;
    int     lvl[4], order[4], n = 0, nv = 0, nc = -1;
    uint8_t mixer = 0x3F, noise = 0xFF, level[3] = { 0, 0, 0 };
    uint16_t period[3] = { 0, 0, 0 };

    for (int v = 0; v < 4; v++)
    {
        t_AweVoice *o = &aweVoice[v];
        lvl[v] = 0;
        if (!modPlaying || o->ins == NULL || o->volume == 0 || (o->until != 0 && aweFrames >= o->until))
            continue;
        int l = (int)(14.5f + 2.0f * log2f((float)o->volume / 64.0f));
        lvl[v] = l < 0 ? 0 : l > 15 ? 15 : l;
        if (lvl[v] == 0)
            continue;
        if (aweInfoFind(o->ins)->noise)
        {
            if (lvl[v] > nv)
            {
                nv = lvl[v];
                nc = v;
            }
            continue;
        }
        int k = n++;
        while (k > 0 && lvl[order[k - 1]] < lvl[v])
        {
            order[k] = order[k - 1];
            k--;
        }
        order[k] = v;
    }
    if (n > chans)
        n = chans;
    int8_t have[3] = { -1, -1, -1 };
    for (int pass = 0; pass < 2; pass++)                // A voice keeps its channel if it can.
        for (int k = 0; k < n; k++)
        {
            if (order[k] < 0)
                continue;
            for (int s = 0; s < chans; s++)
                if (have[s] < 0 && (pass == 1 || aweHad[s] == order[k]))
                {
                    have[s]  = (int8_t)order[k];
                    order[k] = -1;
                    break;
                }
        }
    for (int s = 0; s < 3; s++)
    {
        aweHad[s] = have[s];
        if (have[s] < 0)
            continue;
        t_AweVoice *o = &aweVoice[have[s]];
        float p = aweInfoFind(o->ins)->cycle * (float)o->period / 32.0f;
        period[s] = p < 1 ? 1 : p > 4095 ? 4095 : (uint16_t)p;
        level[s]  = (uint8_t)lvl[have[s]];
        mixer    &= (uint8_t)~(1 << s);
    }
    if (nc >= 0)
    {
        int s = 0;
        for (int i = 0; i < chans; i++)
        {
            if (have[i] < 0)
            {
                s = i;
                break;
            }
            if (level[i] < level[s])
                s = i;
        }
        int np = aweVoice[nc].period / 14;
        noise  = (uint8_t)(np < 1 ? 1 : np > 31 ? 31 : np);
        mixer &= (uint8_t)~(8 << s);
        if (nv > level[s])
            level[s] = (uint8_t)nv;
    }
    if (awePcmOn)
        mixer |= 0x24;                                  // C: the samples'.
    for (int i = 0; i < chans; i++)
        if (level[i] != 0 && !(mixer & (1 << i)))
        {
            NabuConsole_Psg(aweCpu, (uint8_t)(i * 2), (uint8_t)period[i]);
            NabuConsole_Psg(aweCpu, (uint8_t)(i * 2 + 1), (uint8_t)(period[i] >> 8));
        }
    if (noise != 0xFF)
        NabuConsole_Psg(aweCpu, 6, noise);
    NabuConsole_Psg(aweCpu, 7, (uint8_t)(0x40 | mixer));   // The NABU's directions: A out, B in.
    for (int i = 0; i < chans; i++)
        NabuConsole_Psg(aweCpu, (uint8_t)(8 + i), level[i]);
}

// ---------------------------------------------------------------------------
// The keyboard and the joystick
// ---------------------------------------------------------------------------
enum { DIR_LEFT = 1, DIR_RIGHT = 2, DIR_UP = 4, DIR_DOWN = 8 };
static uint8_t  aweStickSel, aweStick[2], aweArrows;
static bool     aweYes, aweCode, aweSkip;              // aweSkip: the button, the space bar, GO, YES or ESC went down.
static uint32_t aweSpaceUntil;
static uint8_t  aweLastChar;

static AWE_HOT void aweKeys(void)
{
    for (;;)
    {
        int b = NabuConsole_Key();
        if (b < 0)
            return;
        if (b >= 0x80 && b < 0x84)
            aweStickSel = (uint8_t)(b & 3);
        else if (b >= 0xA0 && b < 0xC0)
        {
            if (aweStickSel <= 1)
            {
                aweSkip = aweSkip || ((b & 0x10) && !(aweStick[aweStickSel] & 0x10));
                aweStick[aweStickSel] = (uint8_t)(b & 0x1F);
            }
        }
        else if (b >= 0xE0 && b <= 0xE3)                // Right left up down.
            aweArrows |= (uint8_t)(b == 0xE0 ? DIR_RIGHT : b == 0xE1 ? DIR_LEFT : b == 0xE2 ? DIR_UP : DIR_DOWN);
        else if (b >= 0xF0 && b <= 0xF3)
            aweArrows &= (uint8_t)~(b == 0xF0 ? DIR_RIGHT : b == 0xF1 ? DIR_LEFT : b == 0xF2 ? DIR_UP : DIR_DOWN);
        else if (b == 0xE7 || b == 0xE4)                // YES, >>>
            aweYes = aweSkip = true;
        else if (b == 0xF7 || b == 0xF4)
            aweYes = false;
        else if (b == ' ' || b == '\r')                // The space bar, GO: a press.
        {
            aweSpaceUntil = aweFrames + 10;
            aweSkip       = true;
        }
        else if (b == 0x1B)
            aweSkip = true;
        else if (b == 0x7F || b == 8)
            aweLastChar = 8;
        else if (b < 0x80 && ((b | 0x20) >= 'a' && (b | 0x20) <= 'z'))
        {
            if (curPart == PART_PASSWORD)
                aweLastChar = (uint8_t)(b | 0x20);
            else if ((b | 0x20) == 'c')
                aweCode = true;
        }
    }
}

// NABU joystick bits 0-4: left, down, right, up, fire.
static AWE_HOT void aweInput(void)
{
    if (curPart == PART_PASSWORD && aweLastChar != 0)
    {
        aweVars[V_LAST_KEYCHAR] = (int16_t)(aweLastChar & ~0x20);
        aweLastChar = 0;
    }
    uint8_t s = (uint8_t)(aweStick[0] | aweStick[1]);
    uint8_t dir = aweArrows;
    if (s & 1) dir |= DIR_LEFT;
    if (s & 2) dir |= DIR_DOWN;
    if (s & 4) dir |= DIR_RIGHT;
    if (s & 8) dir |= DIR_UP;
    int16_t lr = 0, m = 0, ud = 0, jd = 0;
    if (dir & DIR_RIGHT) { lr = 1; m |= 1; }
    if (dir & DIR_LEFT)  { lr = -1; m |= 2; }
    if (dir & DIR_DOWN)  { ud = jd = 1; m |= 4; }
    if (dir & DIR_UP)    { ud = jd = -1; m |= 8; }
    if (aweType == AT_DOS)
        aweVars[V_HERO_POS_UP_DOWN] = ud;
    aweVars[V_HERO_POS_JUMP_DOWN]  = jd;
    aweVars[V_HERO_POS_LEFT_RIGHT] = lr;
    aweVars[V_HERO_POS_MASK]       = m;
    int16_t action = 0;
    if ((s & 0x10) || aweYes || aweFrames < aweSpaceUntil)
    {
        action = 1;
        m |= 0x80;
    }
    aweVars[V_HERO_ACTION]          = action;
    aweVars[V_HERO_ACTION_POS_MASK] = m;
}

// ---------------------------------------------------------------------------
// The virtual machine: 64 tasks, each run until it yields. A display that is early waits for its time
// (the frame it is due in), and the task goes on from there.
// ---------------------------------------------------------------------------
static uint16_t  aweCalls[64], aweTasks[2][64];
static uint8_t   aweStates[2][64];
static uint8_t  *pc;
static uint8_t   aweSp;
static bool      awePaused, aweSleep;
static int       aweTask = -1;                          // The task a display stopped in, -1: none.
static int       aweScreen;
static uint32_t  aweStampMs, aweWakeMs;
static int16_t   aweDisplayPage = -1;                   // The display waiting for its time.

static AWE_HOT uint32_t aweMs(void)
{
    return (uint32_t)((uint64_t)aweFrames * 1000 / 60);
}

static AWE_HOT uint8_t  fb(void) { return *pc++; }
static AWE_HOT uint16_t fw(void) { uint16_t v = be16(pc); pc += 2; return v; }

static AWE_HOT void sndPlay(uint16_t res, uint8_t freq, uint8_t vol, uint8_t channel)
{
    channel &= 3;
    if (vol == 0)
    {
        aweSoundStop(channel);
        return;
    }
    if (vol > 63)
        vol = 63;
    if (freq > 39)
        freq = 39;
    if (res < aweNum && aweMem[res].status == ST_LOADED)
        aweSoundPlay(channel, aweMem[res].buf, aweMem[res].unpacked, PAULA_FREQ / (awePeriods[freq] * 2), vol);
}

static AWE_HOT void restartAt(int part, int pos)
{
    modPlaying = false;
    aweSoundStopAll();
    resSetupPart(part);
    memset(aweTasks, 0xFF, sizeof(aweTasks));
    memset(aweStates, 0, sizeof(aweStates));
    aweTasks[0][0] = 0;
    aweScreen      = -1;
    if (pos >= 0)
        aweVars[0] = (int16_t)pos;
    aweStampMs = aweMs();
}

static AWE_HOT void setupTasks(void)
{
    if (nextPart != 0)
    {
        restartAt(nextPart, nextPos);
        nextPart = 0;
        nextPos  = -1;
    }
    for (int i = 0; i < 64; i++)
    {
        aweStates[0][i] = aweStates[1][i];
        uint16_t n = aweTasks[1][i];
        if (n != 0xFFFF)
        {
            aweTasks[0][i] = n == 0xFFFE ? 0xFFFF : n;
            aweTasks[1][i] = 0xFFFF;
        }
    }
}

static AWE_HOT void opJmp(void)
{
    pc = segCode + fw();
}

static AWE_HOT void fixUpPalette(int part, int screen)
{
    int pal = -1;
    if (part == 16004 && screen == 0x47)
        pal = 8;
    if (part == 16006 && screen == 0x4A)
        pal = 1;
    if (pal != -1)
        vidChangePal((uint8_t)pal);
}

static AWE_HOT void opCondJmp(void)
{
    uint8_t op = fb(), var = fb();
    int16_t b = aweVars[var], a;
    if (op & 0x80)
        a = aweVars[fb()];
    else if (op & 0x40)
        a = (int16_t)fw();
    else
        a = fb();
    bool expr = false;
    switch (op & 7)
    {
    case 0:
        expr = b == a;
        if (curPart == PART_PROTECTION && var == 0x29 && (op & 0x80) != 0)   // The protection, passed.
        {
            aweVars[0x29] = aweVars[0x1E];
            aweVars[0x2A] = aweVars[0x1F];
            aweVars[0x2B] = aweVars[0x20];
            aweVars[0x2C] = aweVars[0x21];
            aweVars[0x32] = 6;
            aweVars[0x64] = 20;
            expr = true;
        }
        break;
    case 1: expr = b != a; break;
    case 2: expr = b > a; break;
    case 3: expr = b >= a; break;
    case 4: expr = b < a; break;
    case 5: expr = b <= a; break;
    default: break;
    }
    if (expr)
    {
        opJmp();
        if (var == V_SCREEN_NUM && aweScreen != aweVars[V_SCREEN_NUM])
        {
            fixUpPalette(curPart, aweVars[V_SCREEN_NUM]);
            aweScreen = aweVars[V_SCREEN_NUM];
        }
    }
    else
        pc += 2;
}

static AWE_HOT void opUpdateDisplay(void)
{
    uint8_t page = fb();
    if (aweCode)
    {
        aweCode = false;
        if (curPart != PART_PASSWORD && curPart != PART_PROTECTION)
            nextPart = PART_PASSWORD;
    }
    if (aweVars[V_PAUSE_SLICES] != 0)
    {
        uint32_t wake = aweStampMs + (uint32_t)aweVars[V_PAUSE_SLICES] * 1000 / 50;
        if ((int32_t)(wake - aweMs()) > 0)              // Not yet: on from here when it is time.
        {
            aweWakeMs      = wake;
            aweDisplayPage = page;
            aweSleep       = true;
            awePaused      = true;
            return;
        }
    }
    aweStampMs       = aweMs();
    aweVars[0xF7]    = 0;
    vidUpdateDisplay(page);
}

static AWE_HOT void executeTask(void)
{
    while (!awePaused && !aweHalt)
    {
        uint8_t opcode = fb();
        if (opcode & 0x80)
        {
            uint16_t off = (uint16_t)(((opcode << 8) | fb()) << 1);
            useSegVid2 = false;
            t_AwePt pt;
            pt.x = fb();
            pt.y = fb();
            int16_t h = (int16_t)(pt.y - 199);
            if (h > 0)
            {
                pt.y = 199;
                pt.x = (int16_t)(pt.x + h);
            }
            dataBuf = segVid1;
            pData   = segVid1 + off;
            drawShape(0xFF, 64, &pt, 0);
            continue;
        }
        if (opcode & 0x40)
        {
            t_AwePt  pt;
            uint8_t  hi = fb();
            uint16_t off = (uint16_t)(((hi << 8) | fb()) << 1);
            pt.x       = fb();
            useSegVid2 = false;
            if (!(opcode & 0x20))
            {
                if (!(opcode & 0x10))
                    pt.x = (int16_t)((pt.x << 8) | fb());
                else
                    pt.x = aweVars[pt.x];
            }
            else if (opcode & 0x10)
                pt.x = (int16_t)(pt.x + 0x100);
            pt.y = fb();
            if (!(opcode & 8))
            {
                if (!(opcode & 4))
                    pt.y = (int16_t)((pt.y << 8) | fb());
                else
                    pt.y = aweVars[pt.y];
            }
            uint16_t zoom = 64;
            if (!(opcode & 2))
            {
                if (opcode & 1)
                    zoom = (uint16_t)aweVars[fb()];
            }
            else
            {
                if (opcode & 1)
                    useSegVid2 = true;
                else
                    zoom = fb();
            }
            dataBuf = useSegVid2 ? segVid2 : segVid1;
            if (dataBuf == NULL)
                continue;
            pData = dataBuf + off;
            drawShape(0xFF, zoom, &pt, 0);
            continue;
        }
        switch (opcode)
        {
        case 0x00: { uint8_t i = fb(); aweVars[i] = (int16_t)fw(); } break;
        case 0x01: { uint8_t i = fb(), j = fb(); aweVars[i] = aweVars[j]; } break;
        case 0x02: { uint8_t i = fb(), j = fb(); aweVars[i] = (int16_t)(aweVars[i] + aweVars[j]); } break;
        case 0x03:
            if (curPart == 16006 && pc == segCode + 0x6D48)  // The gun's sound would go on: stopped as elsewhere.
                sndPlay(0x5B, 1, 64, 1);
            { uint8_t i = fb(); aweVars[i] = (int16_t)(aweVars[i] + (int16_t)fw()); }
            break;
        case 0x04:
        {
            uint16_t off = fw();
            if (aweSp >= 64)
            {
                aweFail("stack overflow");
                return;
            }
            aweCalls[aweSp++] = (uint16_t)(pc - segCode);
            pc = segCode + off;
            break;
        }
        case 0x05:
            if (aweSp == 0)
            {
                aweFail("stack underflow");
                return;
            }
            pc = segCode + aweCalls[--aweSp];
            break;
        case 0x06: awePaused = true; break;
        case 0x07: opJmp(); break;
        case 0x08: { uint8_t i = fb(); uint16_t n = fw(); aweTasks[1][i & 63] = n; } break;
        case 0x09:
        {
            uint8_t i = fb();
            if (--aweVars[i] != 0)
                opJmp();
            else
                pc += 2;
            break;
        }
        case 0x0A: opCondJmp(); break;
        case 0x0B:
        {
            int num = fw() >> 8;
            if (!(curPart == PART_INTRO && (num == 10 || num == 16)))
                vidNextPal = (uint8_t)num;
            break;
        }
        case 0x0C:
        {
            uint8_t start = fb(), end = fb(), state = fb();
            if (end < start || end >= 64)
                break;
            for (; start <= end; start++)
            {
                if (state == 2)
                    aweTasks[1][start] = 0xFFFE;
                else if (state < 2)
                    aweStates[1][start] = state;
            }
            break;
        }
        case 0x0D: vidSetWork(fb()); break;
        case 0x0E: { uint8_t i = fb(), c = fb(); vidFillPage(i, c); } break;
        case 0x0F: { uint8_t i = fb(), j = fb(); vidCopyPage(i, j, aweVars[V_SCROLL_Y]); } break;
        case 0x10: opUpdateDisplay(); break;
        case 0x11: pc = segCode + 0xFFFF; awePaused = true; break;
        case 0x12:
        {
            uint16_t id = fw();
            uint8_t  x = fb(), y = fb(), col = fb();
            vidDrawString(col, x, y, id);
            break;
        }
        case 0x13: { uint8_t i = fb(), j = fb(); aweVars[i] = (int16_t)(aweVars[i] - aweVars[j]); } break;
        case 0x14: { uint8_t i = fb(); uint16_t n = fw(); aweVars[i] = (int16_t)((uint16_t)aweVars[i] & n); } break;
        case 0x15: { uint8_t i = fb(); uint16_t n = fw(); aweVars[i] = (int16_t)((uint16_t)aweVars[i] | n); } break;
        case 0x16: { uint8_t i = fb(); uint16_t n = fw(); aweVars[i] = (int16_t)((uint16_t)aweVars[i] << (n & 15)); } break;
        case 0x17: { uint8_t i = fb(); uint16_t n = fw(); aweVars[i] = (int16_t)((uint16_t)aweVars[i] >> (n & 15)); } break;
        case 0x18:
        {
            uint16_t res = fw();
            uint8_t  freq = fb(), vol = fb(), ch = fb();
            sndPlay(res, freq, vol, ch);
            break;
        }
        case 0x19:
        {
            uint16_t num = fw();
            if (num == 0)
            {
                modPlaying = false;
                aweSoundStopAll();
                resInvalidateRes();
            }
            else
                resUpdate(num);
            break;
        }
        case 0x1A:
        {
            uint16_t res = fw(), delay = fw();
            uint8_t  pos = fb();
            if (res != 0)
                musLoad(res, delay, pos);
            else if (delay != 0)
                modDelay = delay;
            else
                modPlaying = false;
            break;
        }
        default:
        {
            static char text[40];
            snprintf(text, sizeof(text), "bad opcode %02X at %04X", opcode, (unsigned)(pc - 1 - segCode));
            aweFail(text);
            return;
        }
        }
    }
}

// The tasks until all have yielded, or one waits for its frame.
static AWE_HOT void runTasks(void)
{
    bool resume = false;
    if (aweTask >= 0)
    {
        if ((int32_t)(aweWakeMs - aweMs()) > 0)
            return;
        aweStampMs    = aweMs();
        aweVars[0xF7] = 0;
        vidUpdateDisplay((uint8_t)aweDisplayPage);
        aweDisplayPage = -1;
        resume         = true;
    }
    else
    {
        setupTasks();
        aweInput();
        aweTask = 0;
    }
    for (; aweTask < 64 && !aweHalt; aweTask++)
    {
        int i = aweTask;
        if (!resume)
        {
            if (aweStates[0][i] != 0 || aweTasks[0][i] == 0xFFFF)
                continue;
            pc    = segCode + aweTasks[0][i];
            aweSp = 0;
        }
        resume    = false;
        awePaused = false;
        executeTask();
        if (aweSleep)
        {
            aweSleep = false;
            return;                                     // aweTask stays: on from pc.
        }
        aweTasks[0][i] = (uint16_t)(pc - segCode);
    }
    aweTask = -1;
}

// ---------------------------------------------------------------------------
// Start, and a frame
// ---------------------------------------------------------------------------
static bool aweStart(void)
{
    aweBlock     = NAWE_MEM(aweCpu, NAWE_BLOCK);
    aweScriptBak = aweScriptCur = aweBlock;
    aweVidCur    = aweBlock + NAWE_BLOCK_SIZE - AWE_W * AWE_H / 2;
    if (!resEntries())
    {
        aweErr = "no BANK01 of a release it knows, nor a MEMLIST.BIN";
        return false;
    }
    for (int i = 0; i < 4; i++)
    {
        awePage[i] = NAWE_MEM(aweCpu, NAWE_PAGES + i);
        memset(awePage[i], 0, AWE_W * AWE_H);
    }
    vidNextPal = vidCurrentPal = 0xFF;
    vidBuf[2]  = 1;
    vidBuf[1]  = 2;
    vidSetWork(0xFE);
    memset(aweVars, 0, sizeof(aweVars));
    aweVars[0xBC] = 0x10;                               // As the copy protection leaves them.
    aweVars[0xC6] = 0x80;
    aweVars[0xF2] = aweType == AT_DOS ? 4000 : 6000;
    aweVars[0xDC] = 33;
    if (aweType == AT_DOS)
        aweVars[0xE4] = 20;
    curPart = nextPart = 0;
    nextPos = -1;
    aweTask = -1;
    aweDisplayPage = -1;
    restartAt(PART_INTRO, -1);
    char text[64];
    snprintf(text, sizeof(text), "%s release, %d resources", aweType == AT_DOS ? "PC" : aweType == AT_AMIGA ? "Amiga" : "Atari ST", aweNum);
    aweLog(text);
    return !aweHalt;
}

static AWE_HOT void aweFrame(void)
{
    aweFrames++;
    aweKeys();
    if (aweBegin)                                       // Not in NabuAwe_Start: that may be in a job of Core 0's.
    {
        aweBegin = false;
        aweOk    = aweStart();
        if (!aweOk)
        {
            static char text[96];
            snprintf(text, sizeof(text), "%s cannot start: %s", aweFolder, aweErr != NULL ? aweErr : "?");
            aweLog(text);
        }
    }
    if (!aweOk || aweHalt)
        return;
    if (aweSkip && curPart == PART_INTRO && nextPart == 0 && aweFrames > 60)   // Not by the key that started the game.
    {
        nextPart = PART_WATER;                          // As its access code does.
        nextPos  = 10;
        aweSpaceUntil = 0;
        aweLog("introduction skipped");
    }
    aweSkip = false;
    int shown = aweShown;
    for (int pass = 0; pass < 8 && !aweHalt; pass++)    // Until a display is made, or one waits.
    {
        runTasks();
        if (aweTask >= 0 || aweShown != shown)
            break;
    }
    musFrame();
    aweSound();
}

void AWE_HOT NabuAwe_Line(t_Z80CPU *cpu)
{
    if (!aweOn)
        return;
#ifdef NABU_HOST
    awePcmPump();
#endif
    if (!picStep(cpu))
        return;
#ifdef PIC_OUT
    picOut(cpu);
#endif
    if (picY == 0)
        aweFrame();
    if (picY == 240)
    {
#ifdef PIC_OUT
        picOutShow(cpu);
#else
        if (picDue())
            picShow(cpu);
#endif
#ifdef NABU_HOST
        NabuHost_AweFrame();
#endif
    }
}

#ifndef NABU_HOST
void AWE_HOT NabuAwe_Run(t_Z80CPU *cpu)
{
    NabuAwe_Line(cpu);
    picPace();
}
#endif

void NabuAwe_Start(t_Z80CPU *cpu, const char *folder)
{
    aweCpu = cpu;
    snprintf(aweFolder, sizeof(aweFolder), "%s", folder);
    if (awePcmLvl[255] == 0)                            // The AY's levels are 3 dB apart: 15 + 2 log2(amplitude).
        for (int i = 0; i < 256; i++)
        {
            int l = i == 0 ? 0 : (int)(15.0f + 2.0f * log2f((float)i / 255.0f) + 0.5f);
            awePcmLvl[i] = (uint8_t)(l < 0 ? 0 : l > 15 ? 15 : l);
        }
#ifndef NABU_HOST
    aweRate = AWE_PCM_RATE;
#else
    aweRate = 15720;
#endif
    memset(aweChan, 0, sizeof(aweChan));
    memset(aweVoice, 0, sizeof(aweVoice));
    memset(aweInfo, 0, sizeof(aweInfo));
    aweInfoNext = 0;
    awePcmOn    = false;
    modPlaying  = false;
    modOrder    = NULL;
    aweStickSel = 0;
    aweStick[0] = aweStick[1] = 0;
    aweArrows   = 0;
    aweYes = aweCode = aweSkip = false;
    aweSpaceUntil = 0;
    aweLastChar = 0;
    aweFrames   = 0;
    aweShown    = -1;
    aweHalt     = false;
    aweErr      = NULL;
    for (int s = 0; s < 3; s++)
        aweHad[s] = -1;

    memset(picRgb, 0, sizeof(picRgb));
    picRgbNew = true;
    memset(picBuf, 0, sizeof(picBuf));
#ifdef PIC_OUT
    picOutStart();
#endif
    picTimeStart();
    picStart(cpu);
#ifdef PIC_TMS
    picTmsTop = AWE_TOP;                                    // A TMS9918A's 192 lines.
    picTmsH   = AWE_H;
#endif
    for (int y = 0; y < PIC_LINES; y++)
        picLine[y].on = true;
    picBorder = 0;

    aweOk      = false;
    aweBegin   = true;
    aweOn      = true;
    f18Restore = true;
}

void NabuAwe_Stop(t_Z80CPU *cpu)
{
    aweOn = false;
#ifndef NABU_HOST
    hw_clear_bits(&timer1_hw->inte, 1u << AWE_PCM_ALARM);   // No more of its interrupts: its code may go.
    timer1_hw->intr = 1u << AWE_PCM_ALARM;
#endif
    if (awePcmOn)
        awePcmEnd();
    for (int r = 8; r < 11; r++)
        NabuConsole_Psg(cpu, (uint8_t)r, 0);
}
