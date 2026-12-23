/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuVideo.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - A video player, with an F18A or a PICO9918
//
//                  Two kinds of file, from the SD card (Core 0 reads it):
//                  .mpg, .mpeg  MPEG-1 (an MPEG program stream: VideoCD and the like), decoded here by pl_mpeg
//                               (Dominic Szablewski, MIT, pl_mpeg.h): the pictures made smaller to fit
//                               256 x 240 and into 250 colours of Y, Cb and Cr (10 x 5 x 5) with an ordered
//                               dither; MP2 sound made one channel at 7860 Hz.
//                  .nvid        Made by mame/nvid.py from any video ffmpeg reads: 256 colours of its own, and a
//                               frame is the 8 x 8 tiles that changed, each of at most 4 colours already (as the
//                               F18A shows them), and its sound, 8 bits. Nothing to decode: for long videos at
//                               the speed of the card.
//
//                  The pictures go to the screen through NabuPic.inl. The sound is the AY's three volumes
//                  together (tones and noise off), a sample at a time from a timer's interrupt: the time
//                  of the sound that has played is the clock the pictures keep to.
//
//                  Keys: YES or the space bar pause, the right and left arrows 10 seconds on and back,
//                  GO shows the time, TV/NABU or ESC the menu. A joystick: left and right, its button pauses.
//
//                  The .nvid file:
//                    0  "NVID", u16 version 1, u16 width, u16 height (8s, at most 256 x 240), u16 frames a second
//                       x 100, u32 frames, u16 sound's rate (0: none), u16 frames from a key frame to the next,
//                       u32 where the index is (0: none), u32 its entries, u32 0
//                   32  256 u16 colours, 0RGB
//                  544  frames: u32 the bytes after it, u16 sound's bytes, those (half a second ahead of the picture: the
//                       first frame has that more), u8 1 key frame, the tiles'
//                       map (a bit a tile, from the left, the lowest bit first), then each tile in it: u8 kind,
//                       0 one colour (1 byte), 1 two (2 bytes, 8 bytes a bit a dot), 2 four (4 bytes, 16 bytes
//                       two bits a dot), 3 64 bytes. Bits and pairs of bits: the leftmost dot highest.
//                  index: u32 where each key frame is.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifdef NAPP_PLUGIN                                     // Built into a .nap (napp/video): napp_fw.h is the firmware.
#include "napp_fw.h"
#include "drivers/NABU/NabuVideo.h"
#else
#include "Z80CPU.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <stdint.h>
#include <math.h>
#include <pico/stdlib.h>

#include "hardware/irq.h"
#include "hardware/sync.h"
#include "hardware/timer.h"

#include "intercore.h"
#include "ESP.h"
#include "drivers/NABU/NabuPC.h"
#include "drivers/NABU/NabuConsole.h"
#include "drivers/NABU/NabuF18A.h"
#include "drivers/NABU/NabuMenu.h"
#include "drivers/NABU/NabuVideo.h"
#endif

#define PIC_COLOURS     256
#define PIC_PIX         uint8_t
#ifdef NFW_QUEUE
#define PIC_DEFER                                       // What is seen changes in the blank (NabuPic.inl picCommit, picOut).
#define PIC_OUT
#endif
#include "NabuPic.inl"
#include "NabuAgiFont.h"

#ifdef NABU_HOST
void NabuHost_Core0(void);
void NabuHost_Log(const char *text);
#endif

#define VID_RATE        7860                            // The sound of an MPEG file: half the lines' rate.
#define VID_RING        16384                           // Samples of sound, waiting.
#define VID_AHEAD       3200                            // Samples to have waiting, if there can be.
#define VID_SND_ALARM   3                               // Timer 1's: alarm 1 is SCI's and Another World's, 2 Doom's.
#define VID_CHUNK       32768                           // Read from the card at a time.
#define VID_NBUF        (256 * 1024)                    // A .nvid's bytes in memory: a frame is always less.
#define VID_HDR         544
#define VID_FAST        (128 * 1024)                    // Memory in the RP2350 for one of the decoder's pictures (352 x 240).
#define PLM_BUFFER_DEFAULT_SIZE (64 * 1024)             // pl_mpeg's buffers: in the PSRAM.

enum { V_NONE, V_MPG, V_NVID };

static t_Z80CPU   *vidCpu;
static bool        vidOn;
static int         vidKind;
static char        vidPath[MAX_IC_FILENAME_LEN];
static uint32_t    vidSize;                             // The file's.
static uint32_t    vidLines, vidFrames, vidShown, vidDecoded, vidUnder;
static int         vidW, vidH, vidX0, vidY0;            // The picture's size and place.
static uint32_t    vidFps100;                           // Frames a second x 100.
static uint32_t    vidRate;                             // The sound's samples a second (0: none).
static bool        vidPaused, vidEnded, vidOsd;
static int         vidEndWait, vidOsdFrames, vidRedesign;   // vidRedesign: frames until new palettes.
static const char *vidErr;
static uint8_t     vidBlack;                            // The colour nearest black.
static uint64_t    vidT0, vidPauseAt, vidPausedUs;      // Without sound: the time.
#ifndef NABU_HOST
static bool        vidSndIrq;
#endif

static void vidLog(const char *text)
{
    debugf("NabuVideo: %s\r\n", text);
#ifdef NABU_HOST
    NabuHost_Log(text);
#endif
}

bool NabuVideo_IsVideo(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && (strcasecmp(dot, ".mpg") == 0 || strcasecmp(dot, ".mpeg") == 0 || strcasecmp(dot, ".nvid") == 0);
}

// ---------------------------------------------------------------------------
// Memory: the PSRAM from NVID_BANK, and some of the RP2350's for the decoder's pictures (it reads them most).
// ---------------------------------------------------------------------------
typedef struct { uint32_t size, used; } t_VidBlk;
static uint8_t *vidHeap, *vidHeapEnd;
static uint8_t  vidFastMem[VID_FAST] __attribute__((aligned(8)));
static uint32_t vidFastUsed;

static void vidHeapReset(void)
{
    t_VidBlk *b = (t_VidBlk *)vidHeap;
    b->size = (uint32_t)(vidHeapEnd - vidHeap);
    b->used = 0;
    vidFastUsed = 0;
}

static void *vidMalloc(size_t n)
{
    size_t need = ((n + 7) & ~(size_t)7) + sizeof(t_VidBlk);
    for (uint8_t *p = vidHeap; p < vidHeapEnd;)
    {
        t_VidBlk *b = (t_VidBlk *)p;
        if (!b->used)
        {
            while (p + b->size < vidHeapEnd && !((t_VidBlk *)(p + b->size))->used)
                b->size += ((t_VidBlk *)(p + b->size))->size;
            if (b->size >= need)
            {
                if (b->size - need >= 64)
                {
                    t_VidBlk *r = (t_VidBlk *)(p + need);
                    r->size = b->size - (uint32_t)need;
                    r->used = 0;
                    b->size = (uint32_t)need;
                }
                b->used = 1;
                return p + sizeof(t_VidBlk);
            }
        }
        p += b->size;
    }
    return NULL;
}

static bool vidIsFast(void *q)
{
    return (uint8_t *)q >= vidFastMem && (uint8_t *)q < vidFastMem + VID_FAST;
}

static void vidFree(void *q)
{
    if (q != NULL && !vidIsFast(q))                     // The fast memory is given back all at once.
        ((t_VidBlk *)((uint8_t *)q - sizeof(t_VidBlk)))->used = 0;
}

static void *vidRealloc(void *q, size_t n)
{
    if (q == NULL)
        return vidMalloc(n);
    size_t have = vidIsFast(q) ? 0 : ((t_VidBlk *)((uint8_t *)q - sizeof(t_VidBlk)))->size - sizeof(t_VidBlk);
    if (n <= have)
        return q;
    void *r = vidMalloc(n);
    if (r != NULL)
    {
        memcpy(r, q, have);
        vidFree(q);
    }
    return r;
}

// The decoder's: its pictures (not its buffers) in the fast memory if they fit.
static void *vidPlmMalloc(size_t n)
{
    size_t need = (n + 7) & ~(size_t)7;
    if (n >= 4096 && n != PLM_BUFFER_DEFAULT_SIZE && vidFastUsed + need <= VID_FAST)
    {
        void *p = vidFastMem + vidFastUsed;
        vidFastUsed += (uint32_t)need;
        return p;
    }
    return vidMalloc(n);
}

// ---------------------------------------------------------------------------
// The card: a job for Core 0, and wait.
// ---------------------------------------------------------------------------
enum { VJ_READ, VJ_SIZE };
typedef struct
{
    uint8_t   op;
    bool      ok;
    uint32_t  at, len;
    uint8_t  *buf;
    int       got;
    uint32_t  id;
} t_VidJob;
static t_VidJob vidJob;

static void vidJobRun(void *ctx)
{
    t_VidJob *j   = ctx;
    bool      dir = false;
    if (j->op == VJ_READ)
    {
        j->got = ESP_readFileAt(vidPath, j->at, j->buf, j->len);
        j->ok  = j->got >= 0;
    }
    else
        j->ok = ESP_fileSize(vidPath, &j->len, &dir) && !dir;
    __dmb();
}

static bool vidJobDo(void)
{
    t_Z80CPU *cpu = vidCpu;
    for (int tries = 0; tries < 3; tries++)
    {
        t_CoreMsg msg;
        memset(&msg, 0, sizeof(msg));
        msg.type      = MSG_CORE0_JOB;
        msg.context   = &vidJob;
        msg.requestId = ++vidJob.id;
        msg.jobOp.fn  = vidJobRun;
        msg.jobOp.ctx = &vidJob;
        vidJob.ok     = false;
        __dmb();
        if (!queue_try_add(&cpu->requestQueue, &msg))
            continue;
        uint64_t until = time_us_64() + 4000000;
        while (time_us_64() < until)
        {
#ifdef NABU_HOST
            NabuHost_Core0();
#endif
            NabuConsole_Idle(cpu);
            if (!queue_try_peek(&cpu->responseQueue, &msg) || msg.type != MSG_JOB_COMPLETE)
            {
#ifndef NABU_HOST
                tight_loop_contents();
#endif
                continue;
            }
            queue_try_remove(&cpu->responseQueue, &msg);
            if (msg.context == &vidJob && msg.requestId == vidJob.id)
            {
                __dmb();
                return vidJob.ok;
            }
        }
    }
    return false;
}

// Bytes of the file from at: how many there were (0: the end, -1: it failed).
static int vidRead(uint32_t at, uint8_t *buf, uint32_t len)
{
    if (at >= vidSize)
        return 0;
    if (len > vidSize - at)
        len = vidSize - at;
    int got = 0;
    while ((uint32_t)got < len)
    {
        vidJob.op  = VJ_READ;
        vidJob.at  = at + (uint32_t)got;
        vidJob.buf = buf + got;
        vidJob.len = len - (uint32_t)got > VID_CHUNK ? VID_CHUNK : len - (uint32_t)got;
        if (!vidJobDo() || vidJob.got <= 0)
            return got > 0 ? got : -1;
        got += vidJob.got;
    }
    return got;
}

// ---------------------------------------------------------------------------
// The sound: samples (128 silent) in a ring; the interrupt plays them on the AY's three volumes.
// ---------------------------------------------------------------------------
static uint8_t           vidRing[VID_RING];
static volatile uint32_t vidRingIn, vidRingOut;         // Samples put in, played.
static volatile bool     vidSndOn;
static uint16_t          vidTri[256];                   // A sample's three levels, A B C, 4 bits each.
static uint16_t          vidTriNow = 0xFFFF;
static uint32_t          vidSndAcc;                     // The PC build: lines to samples.

static void __func_in_RAM(vidAy)(uint8_t r, uint8_t v)
{
    Z80CPU_writePhysicalIO(vidCpu, NABU_IO_PSG_ADDR, r);
    Z80CPU_writePhysicalIO(vidCpu, NABU_IO_PSG_DATA, v);
}

static void __func_in_RAM(vidSndTick)(void)
{
    if (!vidSndOn || vidPaused)
        return;
    if (vidRingIn == vidRingOut)
    {
        vidUnder++;
        return;                                         // The last level stays: no click.
    }
    uint16_t t = vidTri[vidRing[vidRingOut % VID_RING]];
    vidRingOut++;
    if (t == vidTriNow)
        return;
    if ((t & 15) != (vidTriNow & 15))
        vidAy(8, (uint8_t)(t & 15));
    if (((t >> 4) & 15) != ((vidTriNow >> 4) & 15))
        vidAy(9, (uint8_t)((t >> 4) & 15));
    if ((t >> 8) != (vidTriNow >> 8))
        vidAy(10, (uint8_t)(t >> 8));
    vidTriNow = t;
}

#ifndef NABU_HOST
static void __func_in_RAM(vidSndIsr)(void)
{
    static uint32_t next;
    timer1_hw->intr = 1u << VID_SND_ALARM;
    if (!vidSndOn)
        return;
    vidSndTick();
    next = (next == 0 ? timer1_hw->timerawl : next) + 1000000 / vidRate;
    if ((int32_t)(next - timer1_hw->timerawl) < 3)
        next = timer1_hw->timerawl + 3;
    timer1_hw->alarm[VID_SND_ALARM] = next;
}
#endif

// The levels of three channels that, added, are nearest each sample.
static void vidTriMake(void)
{
    float amp[16];
    amp[0] = 0.0f;
    for (int l = 1; l < 16; l++)
        amp[l] = powf(2.0f, ((float)l - 15.0f) / 2.0f);  // 3 dB a step.
    float best[256];
    for (int i = 0; i < 256; i++)
        best[i] = 1e9f;
    for (int a = 0; a < 16; a++)
        for (int b = 0; b <= a; b++)
            for (int c = 0; c <= b; c++)
            {
                float s = (amp[a] + amp[b] + amp[c]) / 3.0f * 255.0f;
                int   i = (int)(s + 0.5f);
                for (int k = i - 4; k <= i + 4; k++)
                {
                    if (k < 0 || k > 255)
                        continue;
                    float d = fabsf(s - (float)k);
                    if (d < best[k])
                    {
                        best[k]   = d;
                        vidTri[k] = (uint16_t)(a | (b << 4) | (c << 8));
                    }
                }
            }
    for (int k = 1; k < 256; k++)                       // None near: the one below.
        if (best[k] > 1e8f)
            vidTri[k] = vidTri[k - 1];
}

static void vidSndStart(void)
{
    vidRingIn = vidRingOut = 0;
    vidTriNow = 0xFFFF;
    vidSndAcc = 0;
    if (vidRate == 0)
        return;
    for (int r = 0; r < 11; r++)
        NabuConsole_PsgForget((uint8_t)r);
    for (int r = 0; r < 6; r++)
        vidAy((uint8_t)r, 0);
    vidAy(7, 0x7F);                                     // No tones, no noise: the volumes are the output.
    vidAy(8, 0);
    vidAy(9, 0);
    vidAy(10, 0);
    vidSndOn = true;
#ifndef NABU_HOST
    if (!vidSndIrq)
    {
        irq_handler_t was = irq_get_exclusive_handler(TIMER1_IRQ_3);
        if (was != NULL && was != vidSndIsr)
            irq_remove_handler(TIMER1_IRQ_3, was);
        if (was != vidSndIsr)
            irq_set_exclusive_handler(TIMER1_IRQ_3, vidSndIsr);
        irq_set_enabled(TIMER1_IRQ_3, true);
        vidSndIrq = true;
    }
    hw_set_bits(&timer1_hw->inte, 1u << VID_SND_ALARM);
    timer1_hw->alarm[VID_SND_ALARM] = timer1_hw->timerawl + 50;
#endif
}

static void vidSndStop(void)
{
    vidSndOn = false;
#ifndef NABU_HOST
    hw_clear_bits(&timer1_hw->inte, 1u << VID_SND_ALARM);
    timer1_hw->intr = 1u << VID_SND_ALARM;
#endif
    if (vidCpu != NULL)
    {
        vidAy(7, 0x7F);
        for (int r = 8; r < 11; r++)
            vidAy((uint8_t)r, 0);
        for (int r = 0; r < 11; r++)
            NabuConsole_PsgForget((uint8_t)r);
    }
}

static uint32_t vidRingFree(void)
{
    return VID_RING - (vidRingIn - vidRingOut);
}

static void vidRingPut(uint8_t s)
{
    vidRing[vidRingIn % VID_RING] = s;
    __dmb();
    vidRingIn++;
}

static uint64_t vidUs(void)
{
#ifdef NABU_HOST
    return (uint64_t)vidLines * 1000000 / 15720;
#else
    return time_us_64();
#endif
}

// The time of the video, in ms: of the sound that has played, or the time since it started.
static uint32_t vidNowMs(void)
{
    if (vidRate != 0)
        return (uint32_t)((uint64_t)vidRingOut * 1000 / vidRate);
    uint64_t now = vidPaused ? vidPauseAt : vidUs();
    return (uint32_t)((now - vidT0 - vidPausedUs) / 1000);
}

// ---------------------------------------------------------------------------
// MPEG-1 by pl_mpeg.
// ---------------------------------------------------------------------------
#define PLM_NO_STDIO
#define PLM_MALLOC(sz)          vidPlmMalloc(sz)
#define PLM_FREE(p)             vidFree(p)
#define PLM_REALLOC(p, sz)      vidRealloc(p, sz)
#define PL_MPEG_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wmisleading-indentation"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wdouble-promotion"
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wfloat-conversion"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#include "pl_mpeg.h"
#pragma GCC diagnostic pop

static plm_t        *vidPlm;
static uint32_t      vidFileAt;                         // Where the decoder's buffer reads next.
static uint32_t      vidSrcRate, vidPhase, vidAccN;     // Its sound: its rate, and to VID_RATE.
static float         vidAcc;
static uint8_t       vidYq[256 + 32], vidCq[256 + 48];  // A level (and a dither) to its step.
static uint16_t      vidXmap[256];                      // A dot's column in the frame.
static uint16_t      vidYmap[240];
static double        vidNextT;                          // The next picture's time.
static const uint8_t vidBayer[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };

static void vidPlmLoad(plm_buffer_t *self, void *user)
{
    (void)user;
    if (self->discard_read_bytes)
        plm_buffer_discard_read_bytes(self);
    size_t room = self->capacity - self->length;
    int    got  = vidRead(vidFileAt, self->bytes + self->length, (uint32_t)room);
    if (got <= 0)
    {
        self->has_ended = TRUE;
        return;
    }
    self->length += (size_t)got;
    vidFileAt    += (uint32_t)got;
}

static void vidPlmSeek(plm_buffer_t *self, size_t offset, void *user)
{
    (void)self;
    (void)user;
    vidFileAt = (uint32_t)offset;
}

static size_t vidPlmTell(plm_buffer_t *self, void *user)
{
    (void)self;
    (void)user;
    return vidFileAt;
}

// The colours: 10 of Y, 5 of Cb and of Cr. vidYq[Y + a dither 0-21], vidCq[C + a dither 0-39].
static void vidMpgColours(void)
{
    for (int i = 0; i < 256 + 32; i++)
    {
        int y = i - 11 - 16;
        int q = y < 0 ? 0 : y * 10 / 220;
        vidYq[i] = (uint8_t)(q > 9 ? 9 : q);
    }
    for (int i = 0; i < 256 + 48; i++)
    {
        int c = i - 20 - 28;
        int q = c < 0 ? 0 : c / 40;
        vidCq[i] = (uint8_t)(q > 4 ? 4 : q);
    }
    for (int c = 0; c < 256; c++)
    {
        if (c >= 250)
        {
            picRgb[c] = 0;
            continue;
        }
        float y  = c / 25 == 0 ? 16.0f : 16.0f + (float)(c / 25) * 22.0f + 11.0f;
        float cb = 48.0f + (float)(c / 5 % 5) * 40.0f - 128.0f;
        float cr = 48.0f + (float)(c % 5) * 40.0f - 128.0f;
        float yy = 1.164f * (y - 16.0f);
        float r  = yy + 1.596f * cr, g = yy - 0.392f * cb - 0.813f * cr, b = yy + 2.017f * cb;
        int   ri = (int)(r / 17.0f + 0.5f), gi = (int)(g / 17.0f + 0.5f), bi = (int)(b / 17.0f + 0.5f);
        ri = ri < 0 ? 0 : ri > 15 ? 15 : ri;
        gi = gi < 0 ? 0 : gi > 15 ? 15 : gi;
        bi = bi < 0 ? 0 : bi > 15 ? 15 : bi;
        picRgb[c] = (uint16_t)((ri << 8) | (gi << 4) | bi);
    }
    vidBlack = 0 * 25 + 2 * 5 + 2;
}

// A frame into the picture.
static void __func_in_RAM(vidMpgShow)(plm_frame_t *f)
{
    const uint8_t *Y = f->y.data, *Cb = f->cb.data, *Cr = f->cr.data;
    int            yw = (int)f->y.width, cw = (int)f->cb.width;
    for (int y = 0; y < vidH; y++)
    {
        int            sy  = vidYmap[y];
        const uint8_t *yl  = Y + sy * yw;
        const uint8_t *cbl = Cb + (sy >> 1) * cw, *crl = Cr + (sy >> 1) * cw;
        uint8_t       *out = &picBuf[vidY0 + y][vidX0];
        const uint8_t *d   = vidBayer[y & 3];
        for (int x = 0; x < vidW; x++)
        {
            int sx = vidXmap[x], k = d[x & 3];
            out[x] = (uint8_t)(vidYq[yl[sx] + (k * 22 >> 4)] * 25 + vidCq[cbl[sx >> 1] + (k * 40 >> 4)] * 5 + vidCq[crl[sx >> 1] + ((15 - k) * 40 >> 4)]);
        }
    }
}

static void vidPlace(int w, int h)
{
    // Made smaller to fit, the same in both directions.
    uint32_t s = 65536;
    if ((uint32_t)w * 65536 / 256 > s)
        s = (uint32_t)w * 65536 / 256;
    if ((uint32_t)h * 65536 / 240 > s)
        s = (uint32_t)h * 65536 / 240;
    vidW  = (int)((uint32_t)w * 65536 / s);
    vidH  = (int)((uint32_t)h * 65536 / s);
    vidW  = vidW > 256 ? 256 : vidW;
    vidH  = vidH > 240 ? 240 : vidH;
    vidX0 = ((256 - vidW) / 2) & ~7;
    vidY0 = ((240 - vidH) / 2) & ~7;
#ifdef PIC_TMS
    picTmsTop = vidY0;                                    // A TMS9918A's 192 lines.
    picTmsH   = vidH;
#endif
    for (int x = 0; x < vidW; x++)
    {
        uint32_t sx = (uint32_t)x * s >> 16;
        vidXmap[x] = (uint16_t)(sx < (uint32_t)w ? sx : (uint32_t)w - 1);
    }
    for (int y = 0; y < vidH; y++)
    {
        uint32_t sy = (uint32_t)y * s >> 16;
        vidYmap[y] = (uint16_t)(sy < (uint32_t)h ? sy : (uint32_t)h - 1);
    }
}

static bool vidMpgOpen(void)
{
    plm_buffer_t *b = plm_buffer_create_with_callbacks(vidPlmLoad, vidPlmSeek, vidPlmTell, vidSize, NULL);
    if (b == NULL || b->bytes == NULL)
    {
        vidErr = "No memory";
        return false;
    }
    vidPlm = plm_create_with_buffer(b, TRUE);
    if (vidPlm == NULL || !plm_has_headers(vidPlm) || plm_get_num_video_streams(vidPlm) == 0)
    {
        vidErr = "Not an MPEG-1 video";
        return false;
    }
    int w = plm_get_width(vidPlm), h = plm_get_height(vidPlm);
    if (w <= 0 || h <= 0 || w > 768 || h > 576)
    {
        vidErr = "Its pictures are too big";
        return false;
    }
    vidPlace(w, h);
    vidFps100 = (uint32_t)(plm_get_framerate(vidPlm) * 100.0 + 0.5);
    plm_set_loop(vidPlm, FALSE);
    vidSrcRate = plm_get_num_audio_streams(vidPlm) > 0 ? (uint32_t)plm_get_samplerate(vidPlm) : 0;
    plm_set_audio_enabled(vidPlm, vidSrcRate != 0);
    vidRate  = vidSrcRate != 0 ? VID_RATE : 0;
    vidPhase = 0;
    vidAcc   = 0.0f;
    vidAccN  = 0;
    vidNextT = 0.0;
    vidMpgColours();
    return true;
}

// Sound, until enough waits.
static void vidMpgSound(void)
{
    while (vidSrcRate != 0 && vidRingIn - vidRingOut < VID_AHEAD && vidRingFree() > PLM_AUDIO_SAMPLES_PER_FRAME)
    {
        plm_samples_t *s = plm_decode_audio(vidPlm);
        if (s == NULL)
            break;
        for (unsigned i = 0; i < s->count; i++)
        {
            vidAcc   += s->interleaved[i * 2] + s->interleaved[i * 2 + 1];
            vidAccN  += 2;
            vidPhase += VID_RATE;
            if (vidPhase >= vidSrcRate)
            {
                vidPhase -= vidSrcRate;
                int v = (int)(vidAcc / (float)vidAccN * 127.0f) + 128;
                vidRingPut((uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v));
                vidAcc  = 0.0f;
                vidAccN = 0;
            }
        }
    }
}

static void vidMpgStep(void)
{
    vidMpgSound();
    double now = (double)vidNowMs() / 1000.0;
    for (int n = 0; n < 2 && vidNextT <= now; n++)     // Late: one more, the one shown.
    {
        plm_frame_t *f = plm_decode_video(vidPlm);
        if (f == NULL)
        {
            vidEnded = true;
            break;
        }
        vidDecoded++;
        vidNextT = f->time + (vidFps100 != 0 ? 100.0 / vidFps100 : 0.04);
        if (n == 1 || vidNextT > now)
            vidMpgShow(f);
        vidMpgSound();
    }
}

static void vidMpgSeek(int secs)
{
    double t = (double)vidNowMs() / 1000.0 + secs;
    if (t < 0)
        t = 0;
    plm_seek(vidPlm, t, FALSE);
    vidRingIn = vidRingOut = (uint32_t)(plm_get_time(vidPlm) * VID_RATE);
    vidNextT  = plm_get_time(vidPlm);
    vidPhase  = 0;
    vidAcc    = 0.0f;
    vidAccN   = 0;
}

// ---------------------------------------------------------------------------
// .nvid: the tiles that changed.
// ---------------------------------------------------------------------------
static uint8_t  *vidBuf;                                // The file from vidBufAt, vidBufN bytes of it.
static uint32_t  vidBufAt, vidBufN, vidAt;              // vidAt: the next frame's place in the file.
static uint32_t  vidNframes, vidFrame, vidKeyInt, vidIndexN;
static uint32_t *vidIndex;
static uint8_t   vidTileMap[(32 * 30 + 7) / 8];

static uint16_t vidU16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t vidU32(const uint8_t *p) { return (uint32_t)(p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24)); }

// The bytes from at to at + n in vidBuf: their place there, NULL if they could not be read.
static const uint8_t *vidHave(uint32_t at, uint32_t n)
{
    if (n > VID_NBUF)
        return NULL;
    if (at < vidBufAt || at + n > vidBufAt + vidBufN)
    {
        int got = vidRead(at, vidBuf, VID_NBUF);
        if (got < 0)
            return NULL;
        vidBufAt = at;
        vidBufN  = (uint32_t)got;
        if (at + n > vidBufAt + vidBufN)
            return NULL;
    }
    return vidBuf + (at - vidBufAt);
}

static bool vidNvidOpen(void)
{
    const uint8_t *h = vidHave(0, VID_HDR);
    if (h == NULL || memcmp(h, "NVID", 4) != 0 || vidU16(h + 4) != 1)
    {
        vidErr = "Not a .nvid of nvid.py";
        return false;
    }
    int w = vidU16(h + 6), hh = vidU16(h + 8);
    if (w <= 0 || hh <= 0 || w > 256 || hh > 240 || (w & 7) || (hh & 7))
    {
        vidErr = "Its pictures are not 8s to 256 x 240";
        return false;
    }
    vidW       = w;
    vidH       = hh;
    vidX0      = ((256 - w) / 2) & ~7;
    vidY0      = ((240 - hh) / 2) & ~7;
#ifdef PIC_TMS
    picTmsTop = vidY0;                                    // A TMS9918A's 192 lines.
    picTmsH   = vidH;
#endif
    vidFps100  = vidU16(h + 10);
    vidNframes = vidU32(h + 12);
    vidRate    = vidU16(h + 16);
    vidKeyInt  = vidU16(h + 18);
    uint32_t ix = vidU32(h + 20);
    vidIndexN  = vidU32(h + 24);
    if (vidFps100 == 0 || (vidRate != 0 && (vidRate < 2000 || vidRate > 16000)))
    {
        vidErr = "Its rates are wrong";
        return false;
    }
    int best = 1 << 30;
    for (int c = 0; c < 256; c++)
    {
        picRgb[c] = vidU16(h + 32 + c * 2) & 0x0FFF;
        int v = (picRgb[c] >> 8) + ((picRgb[c] >> 4) & 15) + (picRgb[c] & 15);
        if (v < best)
        {
            best     = v;
            vidBlack = (uint8_t)c;
        }
    }
    vidIndex = NULL;
    if (ix != 0 && vidIndexN > 0 && vidIndexN < 65536 && vidKeyInt > 0)
    {
        vidIndex = vidMalloc(vidIndexN * 4);
        if (vidIndex != NULL && vidRead(ix, (uint8_t *)vidIndex, vidIndexN * 4) != (int)(vidIndexN * 4))
            vidIndex = NULL;
    }
    vidAt    = VID_HDR;
    vidFrame = 0;
    return true;
}

// The next frame: its sound to the ring, its tiles to the picture. False: no more.
static bool __func_in_RAM(vidNvidFrame)(void)
{
    if (vidFrame >= vidNframes)
        return false;
    const uint8_t *p = vidHave(vidAt, 4);
    if (p == NULL)
        return false;
    uint32_t len = vidU32(p);
    p = vidHave(vidAt, 4 + len);
    if (p == NULL || len < 3)
        return false;
    const uint8_t *end = p + 4 + len;
    p += 4;
    uint32_t an = vidU16(p);
    p += 2;
    if (p + an + 1 > end)
        return false;
    for (uint32_t i = 0; i < an && vidRingFree() > 0; i++)
        vidRingPut(p[i]);
    p += an;
    p++;                                                // Key frame or not: the same here.
    int cols = vidW / 8, rows = vidH / 8, tiles = cols * rows, mapN = (tiles + 7) / 8;
    if (p + mapN > end)
        return false;
    memcpy(vidTileMap, p, (size_t)mapN);
    p += mapN;
    for (int t = 0; t < tiles; t++)
    {
        if (!((vidTileMap[t >> 3] >> (t & 7)) & 1))
            continue;
        uint8_t *out = &picBuf[vidY0 + t / cols * 8][vidX0 + t % cols * 8];
        if (p >= end)
            return false;
        uint8_t kind = *p++;
        if (kind == 0)
        {
            for (int y = 0; y < 8; y++)
                memset(out + y * 256, p[0], 8);
            p += 1;
        }
        else if (kind == 1)
        {
            for (int y = 0; y < 8; y++)
                for (int x = 0; x < 8; x++)
                    out[y * 256 + x] = p[(p[2 + y] >> (7 - x)) & 1];
            p += 10;
        }
        else if (kind == 2)
        {
            for (int y = 0; y < 8; y++)
            {
                uint16_t bits = (uint16_t)((p[4 + y * 2] << 8) | p[5 + y * 2]);
                for (int x = 0; x < 8; x++)
                    out[y * 256 + x] = p[(bits >> (14 - x * 2)) & 3];
            }
            p += 20;
        }
        else
        {
            for (int y = 0; y < 8; y++)
                memcpy(out + y * 256, p + y * 8, 8);
            p += 64;
        }
    }
    vidAt += 4 + len;
    vidFrame++;
    vidDecoded++;
    return true;
}

static void vidNvidStep(void)
{
    uint32_t now = vidNowMs();
    // The frames due, and those whose sound is needed: a frame is only copying.
    for (int n = 0; n < 8; n++)
    {
        uint32_t due = (uint32_t)((uint64_t)vidFrame * 100000 / vidFps100);
        bool     snd = vidRate != 0 && vidRingIn - vidRingOut < vidRate / 20;     // nvid.py put it half a second ahead: only if it runs out.
        if (due > now && !snd)
            break;
        if (vidRingFree() < VID_RING / 4)
            break;
        if (!vidNvidFrame())
        {
            vidEnded = true;
            break;
        }
    }
}

static void vidNvidSeek(int secs)
{
    if (vidIndex == NULL)
        return;
    int64_t t = (int64_t)vidNowMs() + secs * 1000;
    int64_t f = t < 0 ? 0 : t * vidFps100 / 100000;
    int64_t k = f / vidKeyInt;
    if (k >= (int64_t)vidIndexN)
        k = vidIndexN - 1;
    vidAt     = vidIndex[k];
    vidFrame  = (uint32_t)(k * vidKeyInt);
    vidRingIn = vidRingOut = vidRate != 0 ? (uint32_t)((uint64_t)vidFrame * 100 * vidRate / vidFps100) : 0;
    if (vidRate != 0 && vidFrame > 0)                   // Its sound is half a second on: silence till then.
        for (uint32_t i = 0; i < vidRate / 2; i++)
            vidRingPut(128);
    if (vidRate == 0)
    {
        uint64_t now = vidUs();
        vidT0       = now - (uint64_t)vidFrame * 100000000 / vidFps100;
        vidPausedUs = 0;
        vidPauseAt  = now;
    }
}

// ---------------------------------------------------------------------------
// A line of text below the picture, if there is room.
// ---------------------------------------------------------------------------
static void vidText(int x, int y, const char *s, uint8_t fg, uint8_t bg)
{
    for (; *s && x <= 250; s++, x += 6)
    {
        int            c = (uint8_t)*s;
        const uint8_t *g = agiFont[(c < 32 || c > 127 ? '?' : c) - 32];
        for (int r = 0; r < 8; r++)
            for (int k = 0; k < 6; k++)
                picBuf[y + r][x + k] = (g[r] << k) & 0x80 ? fg : bg;
    }
}

static void vidShowOsd(void)
{
    int y0 = vidErr != NULL ? 116 : 232;
    if (vidErr == NULL && vidY0 + vidH > 232)           // The picture is there.
        return;
    for (int y = y0; y < y0 + 8; y++)
        memset(picBuf[y], vidBlack, 256);
    if (!vidOsd && !vidPaused && vidErr == NULL)
        return;
    char     line[48];
    uint32_t t = vidNowMs() / 1000;
    if (vidErr != NULL)
        snprintf(line, sizeof(line), "%s", vidErr);
    else if (vidKind == V_NVID && vidFps100 != 0)
    {
        uint32_t all = (uint32_t)((uint64_t)vidNframes * 100 / vidFps100);
        snprintf(line, sizeof(line), "%s%lu:%02lu / %lu:%02lu", vidPaused ? "Paused  " : "", (unsigned long)(t / 60), (unsigned long)(t % 60),
                 (unsigned long)(all / 60), (unsigned long)(all % 60));
    }
    else
        snprintf(line, sizeof(line), "%s%lu:%02lu", vidPaused ? "Paused  " : "", (unsigned long)(t / 60), (unsigned long)(t % 60));
    uint8_t white = 0;
    int     best  = -1;
    for (int c = 0; c < 256; c++)
    {
        int v = (picRgb[c] >> 8) + ((picRgb[c] >> 4) & 15) + (picRgb[c] & 15);
        if (v > best)
        {
            best  = v;
            white = (uint8_t)c;
        }
    }
    vidText(4, y0, line, white, vidBlack);
}

static void vidPause(bool on)
{
    if (on == vidPaused)
        return;
    uint64_t now = vidUs();
    if (on)
        vidPauseAt = now;
    else
        vidPausedUs += now - vidPauseAt;
    vidPaused = on;
}

static void vidKeys(t_Z80CPU *cpu)
{
    for (;;)
    {
        int b = NabuConsole_Key();
        if (b < 0)
            break;
        if (b == 0xEA || b == 0x1B)
        {
            NabuMenu_Return(cpu);
            return;
        }
        if (vidErr != NULL)
            continue;
        if (b == 0xE7 || b == ' ')                      // YES, space.
        {
            vidPause(!vidPaused);
            vidOsdFrames = 120;
        }
        else if (b == 0xE0 || b == 0xE1)                // Right, left.
        {
            int secs = b == 0xE0 ? 10 : -10;
            if (vidKind == V_MPG)
                vidMpgSeek(secs);
            else
                vidNvidSeek(secs);
            vidEnded     = false;
            vidEndWait   = 0;
            vidOsdFrames = 120;
            vidRedesign  = 3;
        }
        else if (b == '\r')
            vidOsdFrames = 180;
    }
}

// ---------------------------------------------------------------------------
// The console.
// ---------------------------------------------------------------------------
void __func_in_RAM(NabuVideo_Line)(t_Z80CPU *cpu)
{
    if (!vidOn)
        return;
    vidLines++;
#ifdef NABU_HOST
    if (vidSndOn)                                       // The interrupt's samples, by the lines.
    {
        vidSndAcc += vidRate;
        while (vidSndAcc >= 15720)
        {
            vidSndAcc -= 15720;
            vidSndTick();
        }
    }
#endif
    if (!picStep(cpu))
        return;
    PIC_LINE(cpu);
    if (picY == 0)
    {
        vidFrames++;
        vidKeys(cpu);
        if (!vidOn)
            return;
        if (vidErr == NULL && !vidPaused && !vidEnded)
        {
            if (vidKind == V_MPG)
                vidMpgStep();
            else
                vidNvidStep();
        }
        if (vidEnded && vidRingIn == vidRingOut && ++vidEndWait > 60)
        {
            NabuMenu_Return(cpu);                       // All of it played.
            return;
        }
        if (vidDecoded > 0 && vidRedesign > 0 && --vidRedesign == 0)
        {
            picDesign = true;                           // The first pictures, not the black before them.
            picWait   = 0;
        }
        if (vidOsdFrames > 0)
            vidOsdFrames--;
        bool osd = vidOsdFrames > 0;
        if (osd || vidOsd || vidPaused)
        {
            vidOsd = osd;
            vidShowOsd();
        }
    }
    if (picY == 240)
    {
        if (PIC_DUE())
        {
            PIC_SHOW(cpu);
            vidShown++;
        }
#ifdef NABU_HOST
        NabuHost_VideoFrame();
#endif
    }
}

#ifndef NABU_HOST
void __func_in_RAM(NabuVideo_Run)(t_Z80CPU *cpu)
{
    NabuVideo_Line(cpu);
    picPace();
}
#endif

void NabuVideo_Start(t_Z80CPU *cpu, const char *path)
{
    snprintf(vidPath, sizeof(vidPath), "%s", path);     // Before the PSRAM it is in is used.
    vidCpu     = cpu;
    vidHeap    = NVID_MEM(cpu);
    vidHeapEnd = vidHeap + (size_t)NVID_BANKS * MEMORY_PAGE_SIZE;
    vidHeapReset();
    vidLines = vidFrames = vidShown = vidDecoded = vidUnder = 0;
    vidPaused = vidEnded = vidOsd = false;
    vidEndWait = vidOsdFrames = 0;
    vidRedesign = 3;
    vidErr      = NULL;
    vidPlm      = NULL;
    vidRate     = 0;
    vidFps100   = 0;
    vidFileAt   = 0;
    vidBuf      = NULL;
    vidBufAt    = vidBufN = 0;
    vidNframes  = vidFrame = 0;
    vidPausedUs = 0;
    vidT0       = vidUs();
    vidRingIn   = vidRingOut = 0;
    vidW = vidH = vidX0 = vidY0 = 0;
    vidTriMake();

    const char *dot = strrchr(vidPath, '.');
    vidKind = dot != NULL && strcasecmp(dot, ".nvid") == 0 ? V_NVID : V_MPG;
    memset(picRgb, 0, sizeof(picRgb));
    vidBlack = 0;

    vidJob.op = VJ_SIZE;
    if (!vidJobDo())
        vidErr = "Can't read the file";
    else
        vidSize = vidJob.len;
    if (vidErr == NULL && vidKind == V_NVID)
    {
        vidBuf = vidMalloc(VID_NBUF);
        if (vidBuf == NULL)
            vidErr = "No memory";
        else
            vidNvidOpen();
    }
    else if (vidErr == NULL)
        vidMpgOpen();
    if (vidErr != NULL)
    {
        vidRate = 0;
        memset(picRgb, 0, sizeof(picRgb));
        picRgb[1] = 0xFFF;
        vidBlack  = 0;
    }

    picRgbNew = true;
    PIC_BEGIN();
    picTimeStart();
    picStart(cpu);
    memset(picBuf, vidBlack, sizeof(picBuf));           // After picStart, which clears it.
    for (int y = 0; y < PIC_LINES; y++)
        picLine[y].on = true;
    picBorder  = vidBlack;
    vidOn      = true;
    f18Restore = true;
    vidSndStart();

    char log[MAX_IC_FILENAME_LEN + 120];
    if (vidErr != NULL)
        snprintf(log, sizeof(log), "%s: %s", vidPath, vidErr);
    else
        snprintf(log, sizeof(log), "%s: %s %dx%d at %d,%d, %lu.%02lu frames a second, sound %lu Hz", vidPath, vidKind == V_NVID ? "nvid" : "MPEG-1",
                 vidW, vidH, vidX0, vidY0, (unsigned long)(vidFps100 / 100), (unsigned long)(vidFps100 % 100), (unsigned long)vidRate);
    vidLog(log);
    if (vidErr != NULL)
        vidShowOsd();
}

void NabuVideo_Stop(t_Z80CPU *cpu)
{
    (void)cpu;
    vidSndStop();
    vidOn = false;
}
