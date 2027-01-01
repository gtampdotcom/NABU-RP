/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuFlash.c
// Created:         Jan 2027
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - Flashback, from its DOS release's files on the SD card
//
//                  The engine is REminiscence (https://github.com/cyxx/REminiscence), (c) 2005-2019 Gregory
//                  Montoir. Its files are in rs/; what the NABU changed in them is marked "NABU:", and
//                  rs/nabu_sys.cpp is what it needs of a system. This is the NABU's side: the picture, the keys,
//                  the sound, the files and the memory.
//
//                  The engine has loops of its own (the game, a scene, a menu), so it has a stack of its own too:
//                  it runs at the start of a frame until it sleeps, and goes on from there at a later one.
//
//                  The picture is 256x224, all of it on an F18A or a PICO9918 (240 lines); 192 lines are made of it
//                  on a TMS9918A.
//
//                  Sound: the effects, the speech (VOICE.VCE) and the game's short tunes are samples, played by an
//                  interrupt: on all three of the PSG's channels together, which is some 7 bits, or on C alone while
//                  there is music. The scenes' music is its AdLib's notes as tones.
//
// Copyright:       (c) 2027 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////
#include "fb_port.h"

#if defined(NAPP_PARROT) && !(defined(PICO_ON_DEVICE) && PICO_ON_DEVICE)
#define FB_FIBER                                        // The Parrot Cart's simulator: Windows' stacks, as MAME's.
#define FB_HOT
#define FB_FAR
#elif !defined(NABU_HOST)
#define FB_HOT          __attribute__((section(".time_critical.fb")))
#define FB_FAR          __attribute__((section(".psram.fb")))
#else
#define FB_HOT
#define FB_FAR
#endif

#define PIC_COLOURS     256
#define PIC_PIX         uint8_t
#define PIC_DEFER                                       // What is seen changes in the blank (NabuPic.inl picCommit, picOut).
#define PIC_OUT
#define PIC_TMS_ROWS                                    // Which 192 of the 224 lines a TMS9918A shows: fbRows().
#define PIC_REUSE                                       // Tiles of one pattern share a name: a painting has more tiles than there are names.
#ifdef NAPP_PARROT
#define FT_SETS         768                             // A room has many more colours than Another World.
#endif
#include "NabuPic.inl"

#define FB_W            256
#define FB_H            224
#define FB_TOP          8                               // 224 lines in the middle of 240.
#define FB_STACK        (20 * 1024)
#define FB_FILES        400
#define FB_HEAP_BANK    NABU_MSX_CART_BANK

static bool        fbOn, fbBegin, fbRunning, fbEnded, fbHalt, fbQuit;
static char        fbErrText[120];
static const char *fbErr;
static t_Z80CPU   *fbCpu;
static uint32_t    fbFrames, fbDrawn, fbStartFrame;
static char        fbFolder[NAPP_PATH_LEN];
volatile uint8_t   fbContext;

void fbLog(const char *text)
{
    char line[200];
    snprintf(line, sizeof(line), "NabuFlash: %s", text);
    napp->log(line);
}

// ---------------------------------------------------------------------------
// The engine's stack. fbResume: on with the engine, until it yields; fbYield: back here.
// ---------------------------------------------------------------------------
#ifdef NAPP_PARROT
#define FB_SLICE_US     8000                            // A frame's time for the engine, at most: the sound goes on.
static bool        fbInEngine, fbPart;                  // fbPart: it stopped in the middle of its work.
static int         fbLocked;
static uint32_t    fbSliceAt;
#endif
#if !defined(NABU_HOST) && !defined(FB_FIBER)
static uint8_t     fbStackMem[FB_STACK] __attribute__((aligned(8)));
static void       *fbMainSp, *fbEngineSp;

static void __attribute__((naked, noinline, noipa, section(".time_critical.fb"))) fbSwitch(void **save, void *to)
{
    __asm volatile(
        "push  {r4-r11, lr}     \n"
        "vpush {s16-s31}        \n"
#ifdef NAPP_PARROT                                      // Each stack with its limit, and none in between.
        "mrs   r3, msplim       \n"
        "push  {r2, r3}         \n"
        "mov   r2, sp           \n"
        "str   r2, [r0]         \n"
        "movs  r3, #0           \n"
        "msr   msplim, r3       \n"
        "mov   sp, r1           \n"
        "pop   {r2, r3}         \n"
        "msr   msplim, r3       \n"
#else
        "mov   r2, sp           \n"
        "str   r2, [r0]         \n"
        "mov   sp, r1           \n"
#endif
        "vpop  {s16-s31}        \n"
        "pop   {r4-r11, pc}     \n");
}

static void fbEngine(void)
{
    fbMain();
    fbEnded = true;
    for (;;)
        fbYield();
}

static void fbEngineStart(void)
{
    uint32_t *sp = (uint32_t *)(fbStackMem + FB_STACK);
#ifdef NAPP_PARROT
    cvd_stack(fbStackMem, FB_STACK);                    // The SDK's look at it.
#else
    memset(fbStackMem, 0xA5, FB_STACK);                 // How much is used: fbStackLeft().
#endif
    *--sp = 0;                                          // Two words: 8 bytes aligned as fbEngine begins.
    *--sp = 0;
    *--sp = (uint32_t)(uintptr_t)fbEngine | 1;
    for (int i = 0; i < 8 + 16; i++)
        *--sp = 0;
#ifdef NAPP_PARROT
    *--sp = (uint32_t)(uintptr_t)fbStackMem;            // Its limit.
    *--sp = 0;
#endif
    fbEngineSp = sp;
}

static uint32_t fbStackLeft(void)
{
#ifdef NAPP_PARROT
    return FB_STACK - cvd_stack_used();
#endif
    uint32_t n = 0;
    while (n < FB_STACK && fbStackMem[n] == 0xA5)
        n++;
    return n;
}

static inline void fbResume(void) { fbSwitch(&fbMainSp, fbEngineSp); }
static inline void fbBack(void)   { fbSwitch(&fbEngineSp, fbMainSp); }
#else
// A fiber of its own. The program's own may be deleted at any time: this one is, at the next start.
void *__stdcall CreateFiber(size_t stack, void (__stdcall *fn)(void *), void *arg);
void  __stdcall DeleteFiber(void *fiber);
void  __stdcall SwitchToFiber(void *fiber);
#ifdef FB_FIBER
void *__stdcall ConvertThreadToFiber(void *arg);
static void *fbFiber;
#else
static __attribute__((section("fbhost"))) void *fbFiber = (void *)0;
#endif
static void *fbMainFiber;

static void *fbThisFiber(void)
{
    void *f;
    __asm volatile("movq %%gs:0x20, %0" : "=r"(f));
    return f;
}

static void __stdcall fbEngine(void *arg)
{
    (void)arg;
    fbMain();
    fbEnded = true;
    for (;;)
        fbYield();
}

static void fbEngineStart(void)
{
    if (fbFiber != NULL)
        DeleteFiber(fbFiber);
#ifdef FB_FIBER
    (void)ConvertThreadToFiber(NULL);
#endif
    fbFiber = CreateFiber(256 * 1024, fbEngine, NULL);
}

static uint32_t fbStackLeft(void) { return 0; }

static void fbResume(void)
{
    fbMainFiber = fbThisFiber();
    SwitchToFiber(fbFiber);
}
static void fbBack(void) { SwitchToFiber(fbMainFiber); }
#endif

// What the engine wants done while it waits: the SD card is for the main stack.
enum { FJ_NONE, FJ_READ, FJ_WRITE, FJ_SIZE };
static struct
{
    uint8_t     op;
    bool        ok;
    char        path[NAPP_PATH_LEN];
    uint32_t    at, len;
    void       *buf;
    int         got;
} fbJob;

static void fbJobDo(void)
{
    bool dir = false;
    switch (fbJob.op)
    {
    case FJ_READ:
        fbJob.got = napp->sdRead(fbJob.path, fbJob.at, fbJob.buf, fbJob.len);
        if (fbJob.got < 0)                              // Once more: the card was busy.
            fbJob.got = napp->sdRead(fbJob.path, fbJob.at, fbJob.buf, fbJob.len);
        fbJob.ok = fbJob.got >= 0;
        break;
    case FJ_WRITE:
        fbJob.ok = napp->sdWrite(fbJob.path, fbJob.buf, fbJob.len);
        break;
    case FJ_SIZE:
        fbJob.len = 0;
        fbJob.ok  = napp->sdSize(fbJob.path, &fbJob.len, &dir) && !dir;
        break;
    }
    fbJob.op = FJ_NONE;
#if !defined(NABU_HOST) && !defined(NAPP_PARROT)
    napp->idle();                                       // The keyboard: a level is many of these.
#endif
}

void fbYield(void)
{
    fbBack();
}

void fbFail(const char *text)
{
    snprintf(fbErrText, sizeof(fbErrText), "%s", text);
    fbErr  = fbErrText;
    fbHalt = true;
    fbLog(text);
    for (;;)
        fbBack();
}

uint32_t fbMs(void)
{
#if defined(NABU_HOST)
    return (uint32_t)((uint64_t)fbFrames * 1000 / 60);  // The frames: it is the same every time.
#else
    return napp->millis();
#endif
}

uint32_t fbTime(void)
{
    return fbFrames * 7919u + fbMs();
}

// A byte of the keyboard takes 1.4 ms, the engine's work can take longer.
FB_HOT void fbPoll(void)
{
#ifdef NAPP_PARROT                                      // The console wants its next list: back there, and on in a frame.
    if (!fbInEngine || fbLocked != 0 || time_us_32() - fbSliceAt < FB_SLICE_US)
        return;
    fbPart = true;
    fbBack();
#elif !defined(NABU_HOST)
    static uint32_t last;
    uint32_t now = timer1_hw->timerawl;
    if (now - last < 700)
        return;
    last = now;
    napp->idle();
#endif
}

#ifdef NAPP_PARROT                                      // No interrupt: the sound is made between the engine's slices.
uint32_t fbLock(void)            { return (uint32_t)fbLocked++; }
void     fbUnlock(uint32_t was)  { fbLocked = (int)was; }
#else
uint32_t fbLock(void)            { return napp_lock(); }
void     fbUnlock(uint32_t was)  { napp_unlock(was); }
#endif

// ---------------------------------------------------------------------------
// Memory: the PSRAM from FB_HEAP_BANK. Blocks one after the other, each with its size (bit 0: used) and that of the
// one before it; a search goes on from where the last one ended.
// ---------------------------------------------------------------------------
typedef struct { uint32_t size, before; } t_FbBlock;    // Sizes with this.
static uint8_t   *fbHeap, *fbHeapEnd;
static t_FbBlock *fbRover;
static uint32_t   fbHeapUsed, fbHeapMost;

static inline t_FbBlock *fbNext(t_FbBlock *b) { return (t_FbBlock *)((uint8_t *)b + (b->size & ~1u)); }

static void fbHeapStart(uint8_t *mem, uint32_t len)
{
    fbHeap    = mem;
    fbHeapEnd = mem + len - sizeof(t_FbBlock);
    fbRover   = (t_FbBlock *)fbHeap;
    fbRover->size   = (uint32_t)(fbHeapEnd - fbHeap);
    fbRover->before = 0;
    t_FbBlock *end = (t_FbBlock *)fbHeapEnd;            // Its last: used, and no more after it.
    end->size   = sizeof(t_FbBlock) | 1;
    end->before = fbRover->size;
    fbHeapUsed = fbHeapMost = 0;
}

void *fbMalloc(size_t n)
{
    uint32_t   want = (uint32_t)((n + sizeof(t_FbBlock) + 7) & ~(size_t)7);
#ifdef NAPP_PARROT
    fbPoll();                                           // Loading a level is long, and has many of these.
#endif
    t_FbBlock *b = fbRover, *from = fbRover;
    if (want < 24)
        want = 24;
    for (;;)
    {
        if (!(b->size & 1) && b->size >= want)
            break;
        b = fbNext(b);
        if ((uint8_t *)b >= fbHeapEnd)
            b = (t_FbBlock *)fbHeap;
        if (b == from)
            return NULL;
    }
    if (b->size - want >= 32)
    {
        t_FbBlock *rest = (t_FbBlock *)((uint8_t *)b + want);
        rest->size   = b->size - want;
        rest->before = want;
        fbNext(rest)->before = rest->size;
        b->size = want;
    }
    fbHeapUsed += b->size;
    if (fbHeapUsed > fbHeapMost)
        fbHeapMost = fbHeapUsed;
    b->size |= 1;
    fbRover = fbNext(b);
    if ((uint8_t *)fbRover >= fbHeapEnd)
        fbRover = (t_FbBlock *)fbHeap;
    return b + 1;
}

void fbFree(void *p)
{
    if (p == NULL)
        return;
    t_FbBlock *b = (t_FbBlock *)p - 1;
    b->size &= ~1u;
    fbHeapUsed -= b->size;
    t_FbBlock *next = fbNext(b);
    if (!(next->size & 1))
        b->size += next->size;
    if (b->before != 0)
    {
        t_FbBlock *prev = (t_FbBlock *)((uint8_t *)b - b->before);
        if (!(prev->size & 1))
        {
            prev->size += b->size;
            b = prev;
        }
    }
    fbNext(b)->before = b->size;
    fbRover = b;
}

void *fbCalloc(size_t a, size_t b)
{
    void *p = fbMalloc(a * b);
    if (p != NULL)
        memset(p, 0, a * b);
    return p;
}

void *fbRealloc(void *p, size_t n)
{
    void *q = fbMalloc(n);
    if (q != NULL && p != NULL)
    {
        size_t had = (((t_FbBlock *)p - 1)->size & ~1u) - sizeof(t_FbBlock);
        memcpy(q, p, had < n ? had : n);
        fbFree(p);
    }
    return q;
}

static uint8_t fbFront[FB_W * FB_H];                    // Where the game draws: in SRAM.
uint8_t *fbFrontLayer(int size)
{
    (void)size;
    memset(fbFront, 0, sizeof(fbFront));
    return fbFront;
}

// ---------------------------------------------------------------------------
// The files: the folder's names, read once.
// ---------------------------------------------------------------------------
typedef struct { uint32_t size; char name[28]; } t_FbFile;
static t_FbFile *fbFiles;
static int       fbFileCount;

static void fbFilesRead(void)
{
    static t_NappDirEnt ents[16];
    fbFiles     = fbMalloc(FB_FILES * sizeof(t_FbFile));
    fbFileCount = 0;
    char first[NAPP_ENT_NAME] = "";
    for (uint32_t start = 0; fbFiles != NULL;)
    {
        int n = napp->sdList(fbFolder, start, ents, 16);
        if (n <= 0 || (start > 0 && strcmp(ents[0].name, first) == 0))     // No paging: the first ones again.
            break;
        if (start == 0)
            snprintf(first, sizeof(first), "%s", ents[0].name);
        start += (uint32_t)n;
        for (int i = 0; i < n && fbFileCount < FB_FILES; i++)
            if (!ents[i].isDir && strlen(ents[i].name) < sizeof(fbFiles[0].name))
            {
                fbFiles[fbFileCount].size = ents[i].size;
                strcpy(fbFiles[fbFileCount++].name, ents[i].name);
            }
    }
}

bool fbFind(const char *name, char *out, size_t outSize, uint32_t *size)
{
    for (int i = 0; i < fbFileCount; i++)
        if (strcasecmp(fbFiles[i].name, name) == 0)
        {
            snprintf(out, outSize, "%s", fbFiles[i].name);
            *size = fbFiles[i].size;
            return true;
        }
    return false;
}

static void fbJobPath(const char *name)
{
    snprintf(fbJob.path, sizeof(fbJob.path), "%s%s%s", fbFolder, fbFolder[0] != 0 ? "/" : "", name);
}

static bool fbJobWait(int op)
{
    fbJob.op = (uint8_t)op;
    while (fbJob.op != FJ_NONE)
        fbBack();
    return fbJob.ok;
}

int fbRead(const char *name, uint32_t at, void *buf, uint32_t len)
{
    fbJobPath(name);
    fbJob.at  = at;
    fbJob.buf = buf;
#ifdef NAPP_PARROT
    if (len > 8192)                                     // The rest is asked for again: a list in between.
        len = 8192;
#endif
    fbJob.len = len;
    return fbJobWait(FJ_READ) ? fbJob.got : -1;
}

bool fbWrite(const char *name, const void *buf, uint32_t len)
{
    fbJobPath(name);
    fbJob.buf = (void *)buf;
    fbJob.len = len;
    return fbJobWait(FJ_WRITE);
}

bool fbSaveSize(const char *name, uint32_t *size)
{
    fbJobPath(name);
    bool ok = fbJobWait(FJ_SIZE);
    *size = fbJob.len;
    return ok;
}

// ---------------------------------------------------------------------------
// The picture
// ---------------------------------------------------------------------------
static bool    fbBorderNew;
static uint8_t fbLift[64];                              // 255 * (v / 255)^0.7, by v / 4.

void fbColour(int i, uint8_t r, uint8_t g, uint8_t b)
{
#if defined(PIC_TMS) && !defined(NAPP_PARROT)           // (There NabuPic.inl does it.)
    if (picTms)                                         // Its 15 colours are bright: the dark ones here are made so.
    {
        r = fbLift[r >> 2];
        g = fbLift[g >> 2];
        b = fbLift[b >> 2];
    }
#endif
    uint16_t c = (uint16_t)(((r >> 4) << 8) | ((g >> 4) << 4) | (b >> 4));
    if (picRgb[i] == c)
        return;
    picRgb[i]   = c;
    picRgbNew   = true;
    fbBorderNew = true;
}

FB_HOT void fbCopy(int x, int y, int w, int h, const uint8_t *buf, int pitch)
{
    if (x < 0 || y < 0 || x + w > FB_W || y + h > FB_H)
        return;
    for (int i = y; i < y + h; i++)
        memcpy(&picBuf[FB_TOP + i][x], buf + i * pitch + x, (size_t)w);
}

// A picture is there. shake: it is that many lines lower, once.
void fbShow(int shake)
{
    if (shake > 0 && shake < FB_H)
    {
        for (int y = FB_H - 1; y >= shake; y--)
            memcpy(picBuf[FB_TOP + y], picBuf[FB_TOP + y - shake], FB_W);
        for (int y = 0; y < shake; y++)
            memset(picBuf[FB_TOP + y], picBorder, FB_W);
    }
    fbDrawn++;
}

// Where letters are. Their lines 0 to 5 have to be seen; line 6 is mostly their shadow and line 7 is empty. Every seven
// lines of a text have one of those two, which fbRows() leaves out. The last text of a line counts.
#ifdef PIC_TMS
static uint8_t fbTextLine[FB_H];
#endif
FB_HOT void fbText(int y)
{
#ifdef PIC_TMS
    static const uint8_t need[8] = { 6, 6, 6, 6, 6, 6, 1, 0 };
    if (y >= 0 && y + 8 <= FB_H)
        memcpy(&fbTextLine[y], need, 8);
#else
    (void)y;
#endif
}

// A TMS9918A: of every seven lines one is left out, the one most like the next. It stays the same one until another is
// much better, so that the picture does not shake.
static void fbRows(bool first)
{
    static uint8_t drop[FB_H / 7];
    int            out = 0;
    for (int g = 0; g < FB_H / 7; g++)
    {
        uint32_t cost[7], best = 0;
        if (first)
            drop[g] = 3;
        else
        {
            for (int i = 0; i < 7; i++)
            {
                int y = FB_TOP + g * 7 + i;
                cost[i] = 0;
                if (y + 1 < FB_TOP + FB_H)
                    for (int x = 0; x < FB_W; x++)
                        cost[i] += picBuf[y][x] != picBuf[y + 1][x];
                else
                    cost[i] = FB_W;
                cost[i] += (uint32_t)fbTextLine[y - FB_TOP] * FB_W;
                if (cost[i] < cost[best])
                    best = (uint32_t)i;
            }
            if (cost[drop[g]] > cost[best] + 24 || (cost[best] == 0 && cost[drop[g]] > 0))
                drop[g] = (uint8_t)best;
        }
        for (int i = 0; i < 7; i++)
            if (i != drop[g])
                picTmsRow[out++] = (uint8_t)(FB_TOP + g * 7 + i);
    }
}

// The lines over and under it, and the border: the darkest colour there is.
static void fbBorder(void)
{
    int best = 0, dark = 1 << 20;
    for (int i = 0; i < 256; i++)
    {
        int r = picRgb[i] >> 8, g = (picRgb[i] >> 4) & 15, b = picRgb[i] & 15, d = r * 3 + g * 5 + b * 2;
        if (d < dark)
        {
            dark = d;
            best = i;
        }
    }
    fbBorderNew = false;
    if (best == picBorder && picBuf[0][0] == best)
        return;
    picBorder = (uint16_t)best;
    for (int y = 0; y < FB_TOP; y++)
    {
        memset(picBuf[y], best, FB_W);
        memset(picBuf[FB_TOP + FB_H + y], best, FB_W);
    }
}

// ---------------------------------------------------------------------------
// Sound. An interrupt plays a sample each time, and mixes the next FB_BLOCK when half of what is ready has gone; the
// notes' time goes by with them.
// ---------------------------------------------------------------------------
#define FB_AY_CLOCK     1789773                         // 3.579545 MHz / 2.
#define FB_BLOCK        32
#define FB_VOICES       16
#ifdef NAPP_PARROT                                      // A TV frame's list has 100 samples: they are made a frame at a time.
#undef FB_BLOCK
#define FB_BLOCK        25
#define FB_SND_RATE     (ARC_PCM_RATE_Q8 / 256)
#elif !defined(NABU_HOST)
#define FB_SND_ALARM    1
#define FB_SND_RATE     8000
#define FB_BIAS_STEP    2
#else
#define FB_SND_RATE     15720                           // A line.
#define FB_BIAS_STEP    1
#endif
typedef struct
{
    uint8_t  ch, key, note, level, steps;
    uint16_t decay, release, left;                      // Ticks a step of 3 dB.
    bool     on;
    uint32_t when;
} t_FbNote;
static t_FbNote      fbNotes[FB_VOICES];
static uint8_t       fbLvl[256];
static uint16_t      fbPeriod[128];
#ifdef NAPP_PARROT
static uint8_t       fbRing[ARC_PCM_N];
#else
static uint8_t       fbRing[FB_BLOCK * 2];
#endif
static uint8_t       fbRingAt;
static bool          fbRingOn[2], fbPcm;
static bool          fbTri;                             // The samples have all three channels.
static uint16_t      fbDac[256];                        // Their levels for it: A, B and C, 4 bits each.
static int           fbBias;                            // The samples' middle: it goes up and down slowly, or it clicks.
static volatile bool fbSndOn;
static uint8_t       fbAyReg[16];
static uint16_t      fbAyKnown;
static int8_t        fbVoice[3] = { -1, -1, -1 };
static uint32_t      fbNoteCount, fbNoteAcc;
static uint8_t       fbDrumNoise, fbDrumLevel, fbDrumLeft;

uint32_t fbRate(void) { return FB_SND_RATE; }

static FB_HOT void fbAy(uint8_t r, uint8_t v)
{
    if (((fbAyKnown >> r) & 1) && fbAyReg[r] == v)
        return;
    fbAyReg[r] = v;
    fbAyKnown |= (uint16_t)(1u << r);
    Z80CPU_writePhysicalIO(fbCpu, NABU_IO_PSG_ADDR, r);
    Z80CPU_writePhysicalIO(fbCpu, NABU_IO_PSG_DATA, v);
}

// The notes on the channels there are: the loudest first, each on the one it had if it can.
static FB_HOT void fbVoices(void)
{
    if (fbTri)
    {
        fbVoice[0] = fbVoice[1] = fbVoice[2] = -1;
        fbAy(7, 0x7F);                                  // No tone, no noise: a channel is its level.
        return;
    }
#ifdef NAPP_PARROT
    int     n = 3, pick[3], np = 0;                     // The samples take none of them.
#else
    int     n = fbPcm ? 2 : 3, pick[3], np = 0;
#endif
    uint8_t mixer = 0x3F, level[3] = { 0, 0, 0 };
    for (int k = 0; k < n; k++)
    {
        int best = -1;
        for (int i = 0; i < FB_VOICES; i++)
        {
            bool had = false;
            for (int j = 0; j < np; j++)
                had |= pick[j] == i || fbNotes[pick[j]].note == fbNotes[i].note;   // (Two tracks with one note.)
            if (fbNotes[i].on && !had && (best < 0 || fbNotes[i].level > fbNotes[best].level
                || (fbNotes[i].level == fbNotes[best].level && fbNotes[i].when > fbNotes[best].when)))
                best = i;
        }
        if (best < 0)
            break;
        pick[np++] = best;
    }
    int8_t slot[3] = { -1, -1, -1 };
    for (int v = 0; v < n; v++)
        for (int j = 0; j < np; j++)
            if (pick[j] >= 0 && pick[j] == fbVoice[v])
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
        fbVoice[v] = slot[v];
        if (slot[v] < 0)
            continue;
        const t_FbNote *m = &fbNotes[slot[v]];
        uint16_t        p = fbPeriod[m->note & 127];
        fbAy((uint8_t)(v * 2), (uint8_t)p);
        fbAy((uint8_t)(v * 2 + 1), (uint8_t)(p >> 8));
        level[v] = m->level;
        mixer   &= (uint8_t)~(1u << v);
    }
    if (fbDrumLeft > 0)
    {
        int v = 0;                                      // A free one, else the quietest has the noise with it.
        for (int i = 1; i < n; i++)
            if (level[i] < level[v])
                v = i;
        fbAy(6, fbDrumNoise);
        mixer &= (uint8_t)~(8u << v);
        if (level[v] < fbDrumLevel)
            level[v] = fbDrumLevel;
    }
#ifndef NAPP_PARROT
    if (fbPcm)
        mixer |= 0x24;                                  // C: the samples'.
#endif
    fbAy(7, (uint8_t)(0x40 | mixer));                   // The NABU's directions: A out, B in.
    for (int v = 0; v < n; v++)
        fbAy((uint8_t)(8 + v), level[v]);
}

// An OPL2's rate as 64ths of a second for 3 dB: it is about 39 s for 96 dB at 1, half that at 2...
static FB_HOT uint16_t fbRateTicks(int rate)
{
    return rate <= 0 ? 0 : rate > 7 ? 1 : (uint16_t)(78 >> (rate - 1));
}

void FB_HOT fbNoteOn(int ch, int key, int note, int vel, int decay, int steps, int release, int drum)
{
    int lvl = fbLvl[vel < 0 ? 0 : vel > 127 ? 255 : vel * 2];
    if (drum != 0)                                      // 6 bass, 7 snare, 8 tom, 9 cymbal, 10 hi-hat.
    {
        static const uint8_t noise[5] = { 31, 12, 24, 3, 1 }, len[5] = { 5, 6, 6, 10, 3 };
        int d = drum < 6 ? 0 : drum > 10 ? 4 : drum - 6;
        fbDrumNoise = noise[d];
        fbDrumLeft  = len[d];
        fbDrumLevel = (uint8_t)(lvl > 2 ? lvl - 1 : lvl);
        return;
    }
    t_FbNote *to = NULL;
    for (int i = 0; i < FB_VOICES; i++)
        if (fbNotes[i].on && fbNotes[i].ch == ch && fbNotes[i].key == key)
            to = &fbNotes[i];
    for (int i = 0; i < FB_VOICES && to == NULL; i++)
        if (!fbNotes[i].on)
            to = &fbNotes[i];
    if (to == NULL || lvl == 0)
        return;
    to->ch    = (uint8_t)ch;
    to->key   = (uint8_t)key;
    to->note  = (uint8_t)(note < 24 ? 24 : note > 108 ? 108 : note);
    to->level = (uint8_t)lvl;
    to->decay = fbRateTicks(decay);
    to->steps = (uint8_t)(decay <= 0 ? 0 : steps);
    to->release = fbRateTicks(release);
    to->left  = to->steps > 0 ? to->decay : to->release;
    to->when  = ++fbNoteCount;
    to->on    = true;
}

void FB_HOT fbNoteOff(int ch, int key)
{
    for (int i = 0; i < FB_VOICES; i++)
        if (fbNotes[i].on && fbNotes[i].ch == ch && fbNotes[i].key == key)
            fbNotes[i].on = false;
}

void fbBend(int ch, int cents) { (void)ch; (void)cents; }

void fbNotesOff(void)
{
    for (int i = 0; i < FB_VOICES; i++)
        fbNotes[i].on = false;
    fbDrumLeft = 0;
}

static FB_HOT void fbSndBlock(int half)
{
    int16_t mix[FB_BLOCK];
    bool    any = fbMix(mix, FB_BLOCK);
#ifdef NAPP_PARROT
    fbPcm |= any;
    for (int i = 0; i < FB_BLOCK; i++)
    {
        int s = (any ? mix[i] * 3 / 2 >> 8 : 0) + 128;
        fbRing[half * FB_BLOCK + i] = (uint8_t)(s < 0 ? 0 : s > 255 ? 255 : s);
    }
#else
    fbRingOn[half] = any || fbBias > 0;
    if (fbRingOn[half])
        for (int i = 0; i < FB_BLOCK; i++)
        {
            if (any && fbBias < 128)
                fbBias += FB_BIAS_STEP;
            else if (!any && fbBias > 0)
                fbBias -= FB_BIAS_STEP;
            int s = (any ? mix[i] * 3 / 2 >> 8 : 0) + fbBias;       // An effect alone is rather quiet.
            fbRing[half * FB_BLOCK + i] = (uint8_t)(s < 0 ? 0 : s > 255 ? 255 : s);
        }
#endif
    fbNoteAcc += FB_BLOCK * 64;                         // 64 times a second.
    if (fbNoteAcc >= FB_SND_RATE)
    {
        fbNoteAcc -= FB_SND_RATE;
        for (int i = 0; i < FB_VOICES; i++)
        {
            t_FbNote *m = &fbNotes[i];
            if (m->on && m->left != 0 && --m->left == 0)
            {
                if (m->steps > 0)
                    m->steps--;
                m->left = m->steps > 0 ? m->decay : m->release;
                if (--m->level == 0)
                    m->on = false;
            }
        }
        if (fbDrumLeft > 0)
        {
            fbDrumLeft--;
            fbDrumLevel = fbDrumLevel > 2 ? (uint8_t)(fbDrumLevel - 1) : 1;
        }
    }
    fbVoices();
}

#ifdef NAPP_PARROT
// A TV frame's sound: its samples, if there are any, and the notes'. parrot_drv.inl takes them with the list.
static void fbSndFrame(void)
{
    fbPcm    = false;
    fbRingAt = 0;
    for (int i = 0; i < ARC_PCM_N / FB_BLOCK; i++)
        fbSndBlock(i);
}
static inline uint8_t fbSndNext(void)
{
    return fbRing[fbRingAt < ARC_PCM_N - 1 ? fbRingAt++ : ARC_PCM_N - 1];
}
#else
static FB_HOT void fbSndTick(void)
{
    int at = fbRingAt, half = at / FB_BLOCK;
    if (at % FB_BLOCK == 0)
    {
        bool tri = fbRingOn[half] && fbDrumLeft == 0;
        for (int i = 0; i < FB_VOICES && tri; i++)
            tri = !fbNotes[i].on;
        if (fbRingOn[half] != fbPcm || tri != fbTri)
        {
            fbPcm = fbRingOn[half];
            fbTri = tri;
            fbAyKnown &= (uint16_t)~(7u << 8);
            fbVoices();
        }
        fbSndBlock(half ^ 1);                           // The other half has been played.
    }
    if (fbTri)
    {
        uint16_t d = fbDac[fbRing[at]];
        fbAy(8, d & 15);
        fbAy(9, (d >> 4) & 15);
        fbAy(10, d >> 8);
    }
    else if (fbPcm)
    {
        Z80CPU_writePhysicalIO(fbCpu, NABU_IO_PSG_ADDR, 10);
        Z80CPU_writePhysicalIO(fbCpu, NABU_IO_PSG_DATA, fbLvl[fbRing[at]]);
    }
    fbRingAt = (uint8_t)((at + 1) % (FB_BLOCK * 2));
}
#endif

#if !defined(NABU_HOST) && !defined(NAPP_PARROT)
static void __func_in_RAM(fbSndIsr)(void)
{
    static uint32_t next;
    timer1_hw->intr = 1u << FB_SND_ALARM;
    if (!fbSndOn)
        return;
    next = (next == 0 ? timer1_hw->timerawl : next) + 1000000 / FB_SND_RATE;
    fbSndTick();
    if ((int32_t)(next - timer1_hw->timerawl) < 3)      // Late (a long transfer): on from now.
        next = timer1_hw->timerawl + 3;
    timer1_hw->alarm[FB_SND_ALARM] = next;
}
#endif

static void fbSndQuiet(void)
{
    for (int r = 0; r < 11; r++)
        NabuConsole_PsgForget((uint8_t)r);              // They are written here, not through the console.
    fbAyKnown = 0;
    fbAy(8, 0);
    fbAy(9, 0);
    fbAy(10, 0);
    fbAy(7, 0x7F);
}

static void fbSndGo(bool on)
{
#if !defined(NABU_HOST) && !defined(NAPP_PARROT)
    if (!on)
    {
        fbSndOn = false;
        hw_clear_bits(&timer1_hw->inte, 1u << FB_SND_ALARM);   // No more of its interrupts: its code may go.
        timer1_hw->intr = 1u << FB_SND_ALARM;
    }
#endif
    fbSndQuiet();
    fbPcm = fbTri = fbRingOn[0] = fbRingOn[1] = false;
    fbBias  = 0;
    fbSndOn = on;
#if !defined(NABU_HOST) && !defined(NAPP_PARROT)
    if (on)
    {
        static bool irq;
        if (!irq)
        {
            irq_set_exclusive_handler(TIMER1_IRQ_1, fbSndIsr);
            irq_set_enabled(TIMER1_IRQ_1, true);
            irq = true;
        }
        hw_set_bits(&timer1_hw->inte, 1u << FB_SND_ALARM);
        timer1_hw->alarm[FB_SND_ALARM] = timer1_hw->timerawl + 50;
    }
#endif
}

static void fbTables(void)
{
    for (int i = 0; i < 64; i++)
        fbLift[i] = (uint8_t)(255.0f * powf((float)i / 63.0f, 0.7f) + 0.5f);
    float th = 255.0f * 0.8408964f;                     // A level l is from 255 * 2^((l - 15.5) / 2): 3 dB a step.
    int   l  = 15;
    for (int i = 255; i >= 0; i--)
    {
        while (l > 0 && (float)i < th)
        {
            l--;
            th *= 0.70710678f;
        }
        fbLvl[i] = (uint8_t)(i == 0 ? 0 : l);
    }
#ifndef NAPP_PARROT
    float amp[16], a = 1.0f;                            // Three channels: the sum nearest to each of 256.
    for (int i = 15; i >= 0; i--, a *= 0.70710678f)
        amp[i] = i == 0 ? 0.0f : a;
    for (int i = 0; i < 256; i++)
    {
        float want = (float)i * 3.0f / 255.0f, best = 9.0f;
        for (int x = 0; x < 16; x++)
            for (int y = x; y < 16; y++)
                for (int z = y; z < 16; z++)
                {
                    float d = amp[x] + amp[y] + amp[z] - want;
                    if (d < 0)
                        d = -d;
                    if (d < best)
                    {
                        best     = d;
                        fbDac[i] = (uint16_t)(z | (y << 4) | (x << 8));
                    }
                }
    }
#endif
    float f = 8.1757989f;                               // Note 0; a semitone is 2^(1/12).
    for (int n = 0; n < 128; n++, f *= 1.0594631f)
    {
        int p = (int)((float)FB_AY_CLOCK / (16.0f * f) + 0.5f);
        fbPeriod[n] = (uint16_t)(p < 1 ? 1 : p > 4095 ? 4095 : p);
    }
}

// ---------------------------------------------------------------------------
// The keyboard and the joysticks, as the engine's keys (fb_port.h FK_x): presses and releases. The button held alone
// for a while is the gun's key: a joystick with one button has all there is in a fight.
// ---------------------------------------------------------------------------
#define FB_TAP          8                               // Frames a key with no release is down.
#define FB_HOLD         42                              // And the button, until it is the gun's.
static uint16_t fbQ[64];
static uint8_t  fbQIn, fbQOut;
static uint8_t  fbStickSel, fbStick[2], fbKeysDown;     // fbKeysDown: the arrows of the keyboard, as a stick's bits.
static uint8_t  fbDirs;                                 // All of them.
static uint32_t fbTaps[FK_COUNT];                       // When it is let go; 0: not down.
static uint32_t fbButtonAt;                             // Since when it is held alone; 0: not.

static void fbPost(int key, bool down)
{
    if ((uint8_t)(fbQIn - fbQOut) < 64)
        fbQ[fbQIn++ % 64] = (uint16_t)(key | (down ? FB_DOWN : 0));
}

int fbEvent(void)
{
    return fbQIn == fbQOut ? 0 : fbQ[fbQOut++ % 64];
}

static void fbTap(int key)
{
    if (fbTaps[key] == 0)
        fbPost(key, true);
    fbTaps[key] = fbFrames + FB_TAP;
}

// Stick bits 0-3: left, down, right, up.
static void fbDirsNow(void)
{
    static const uint8_t keys[4] = { FK_LEFT, FK_DOWN, FK_RIGHT, FK_UP };
    uint8_t now = (uint8_t)((fbStick[0] | fbStick[1] | fbKeysDown) & 15);
    for (int i = 0; i < 4; i++)
        if (((now ^ fbDirs) >> i) & 1)
            fbPost(keys[i], (now >> i) & 1);
    fbDirs = now;
}

static void fbKeys(void)
{
    for (;;)
    {
        int b = NabuConsole_Key();
        if (b < 0)
            break;
        if (b >= 0x80 && b < 0x84)
            fbStickSel = (uint8_t)(b & 3);
        else if (b >= 0xA0 && b < 0xC0)
        {
            if (fbStickSel > 1)
                continue;
            uint8_t was = (uint8_t)((fbStick[0] | fbStick[1]) & 0x10);
            fbStick[fbStickSel] = (uint8_t)(b & 0x1F);
            uint8_t now = (uint8_t)((fbStick[0] | fbStick[1]) & 0x10);
            fbDirsNow();
            if (now != was)
            {
                fbPost(FK_BUTTON, now != 0);
                fbButtonAt = now != 0 ? fbFrames : 0;
            }
        }
        else if ((b >= 0xE0 && b <= 0xE3) || (b >= 0xF0 && b <= 0xF3))     // Right left up down.
        {
            static const uint8_t bit[4] = { 4, 1, 8, 2 };
            if (b < 0xF0)
                fbKeysDown |= bit[b & 3];
            else
                fbKeysDown &= (uint8_t)~bit[b & 3];
            fbDirsNow();
        }
        else if (b == 0xE7 || b == 0xF7 || b == 0xE4 || b == 0xF4)     // YES, >>>
            fbPost(FK_ACT, b < 0xF0);
        else if (b == 0xE6 || b == 0xF6)                // NO
            fbPost(FK_GUN, b < 0xF0);
        else if (b == ' ')
            fbTap(FK_GUN);
        else if (b == '\r' || b == '\n')
            fbTap(FK_USE);
        else if (b == 0x1B)
            fbTap(FK_ESC);
        else if (b == 0x7F || b == 8 || b == '\t' || b == 'i' || b == 'I')
            fbTap(FK_INV);
    }
    for (int k = 1; k < FK_COUNT; k++)
        if (fbTaps[k] != 0 && (int32_t)(fbFrames - fbTaps[k]) >= 0)
        {
            fbTaps[k] = 0;
            fbPost(k, false);
        }
    if (fbButtonAt != 0)
    {
        if (fbDirs != 0 || fbContext != NCTX_GAME)
            fbButtonAt = fbFrames;
        else if (fbFrames - fbButtonAt >= FB_HOLD)
        {
            fbPost(FK_BUTTON, false);
            fbTap(FK_GUN);
            fbButtonAt = 0;
        }
    }
}

// ---------------------------------------------------------------------------
// The frame
// ---------------------------------------------------------------------------
static void fbFrame(void)
{
    fbFrames++;
    if (fbFrames == 0)
        fbFrames = 1;
    if (fbHalt)
        return;
    fbKeys();
    if (fbBegin)
    {
        fbBegin = false;
        fbFilesRead();
        if (fbFileCount == 0)
        {
            fbErr  = "its folder could not be read";
            fbHalt = true;
            return;
        }
        char text[60];
        snprintf(text, sizeof(text), "%d files, %lu KB of memory", fbFileCount, (unsigned long)((fbHeapEnd - fbHeap) / 1024));
        fbLog(text);
        fbEngineStart();
        fbSndGo(true);
        fbRunning = true;
    }
    if (!fbRunning)
        return;
#ifdef NAPP_PARROT
    fbSliceAt = time_us_32();
    fbPart    = false;
    for (;;)
    {
        fbInEngine = true;
        fbResume();
        fbInEngine = false;
        if (fbJob.op == FJ_NONE || fbHalt || fbEnded)
            break;
        fbJobDo();
        if (time_us_32() - fbSliceAt > FB_SLICE_US)     // On in the next frame.
        {
            fbPart = true;
            break;
        }
    }
    if (fbPart)                                         // The picture is not whole.
        return;
#else
    for (;;)
    {
        fbResume();
        if (fbJob.op == FJ_NONE || fbHalt || fbEnded)
            break;
        fbJobDo();
    }
#endif
    if (fbBorderNew)
        fbBorder();
#ifdef PIC_TMS
    static uint32_t rowsOf;
#ifdef NAPP_PARROT
    if (rowsOf != fbDrawn)                              // An F18A has 192 lines there too.
#else
    if (picTms && rowsOf != fbDrawn)
#endif
    {
        rowsOf = fbDrawn;
        fbRows(false);
    }
#endif
    if (fbHalt)
        fbSndGo(false);
    else if (fbEnded)                                   // Quit in the game's menu: back to the NABU's.
    {
        fbSndGo(false);
        fbHalt = fbQuit = true;
#ifdef NAPP_PARROT
        fbErr = "You have left the game";
#else
        NabuMenu_Return(fbCpu);
#endif
    }
#ifndef NABU_HOST
    static uint32_t said;
    if (fbFrames - said >= 600)                         // For the log: what it uses.
    {
        static uint32_t drawn;
        char text[100];
        snprintf(text, sizeof(text), "%lu pictures in 10 s, memory %lu KB (most %lu), stack never used %lu", (unsigned long)(fbDrawn - drawn),
                 (unsigned long)(fbHeapUsed / 1024), (unsigned long)(fbHeapMost / 1024), (unsigned long)fbStackLeft());
        drawn = fbDrawn;
        said  = fbFrames;
        fbLog(text);
    }
#endif
}

void FB_HOT NabuFlash_Line(t_Z80CPU *cpu)
{
    if (!fbOn)
        return;
#ifdef NABU_HOST
    if (fbSndOn)
        fbSndTick();                                    // A line: a sample.
#endif
    if (!picStep(cpu))
        return;
#ifdef NAPP_PARROT
    if (picY == 0)
        fbFrame();
    else
    {
        if (!fbPart && picDue())
            picShow(cpu);
        if (fbSndOn)
            fbSndFrame();
    }
#else
    picOut(cpu);
    if (picY == 0)
        fbFrame();
    if (picY == 240)
    {
        picOutShow(cpu);
#ifdef NABU_HOST
        NabuHost_FlashFrame();
#endif
    }
#endif
}

#if !defined(NABU_HOST) && !defined(NAPP_PARROT)
void FB_HOT NabuFlash_Run(t_Z80CPU *cpu)
{
    NabuFlash_Line(cpu);
    picPace();
}
#endif

static void NabuFlash_Start(t_Z80CPU *cpu, const char *path)
{
    fbCpu = cpu;
    snprintf(fbFolder, sizeof(fbFolder), "%s", path);
    char *slash = strrchr(fbFolder, '/');
    if (slash != NULL)
        *slash = 0;
    else
        fbFolder[0] = 0;
    fbHeapStart(nfwPsram.RAM + FB_HEAP_BANK * MEMORY_PAGE_SIZE, (nfwBanks - FB_HEAP_BANK) * MEMORY_PAGE_SIZE);
    fbTables();
    fbContext = NCTX_MENU;

    memset(picRgb, 0, sizeof(picRgb));
    picRgbNew = true;
    memset(picBuf, 0, sizeof(picBuf));
#ifndef NAPP_PARROT
    picOutStart();
#endif
    picTimeStart();
    picStart(cpu);
#ifdef PIC_TMS
    picTmsTop = FB_TOP;                                 // A TMS9918A's 192 lines are made of them.
    picTmsH   = FB_H;
    fbRows(true);
#endif
    for (int y = 0; y < PIC_LINES; y++)
        picLine[y].on = true;
    picBorder = 0;

    fbBegin    = true;
    fbOn       = true;
    f18Restore = true;
}

// Before the menu on TV/NABU, and after it.
static void NabuFlash_Pause(t_Z80CPU *cpu, bool on)
{
    (void)cpu;
    if (!fbRunning || fbHalt)
        return;
    fbSndGo(!on);
    if (!on)                                            // What was held then is not known to be let go.
    {
        fbStick[0] = fbStick[1] = fbKeysDown = 0;
        fbDirsNow();
        fbPost(FK_BUTTON, false);
        fbPost(FK_ACT, false);
        fbButtonAt = 0;
    }
}
