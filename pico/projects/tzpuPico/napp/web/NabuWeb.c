/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuWeb.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - A web browser, with any VDP
//
//                  Pages come by the picoZ80's WiFi (NabuWebNet.inl: HTTP, and HTTPS), or from the network
//                  adapter, by RetroNET's file commands (DJ Sures' NABU Internet Adapter, nabud): the adapter fetches
//                  http:// and https:// URLs itself. Pages on the SD card are read by Core 0 (file: URLs, and what the menu starts: a .htm or .html, or a .url
//                  whose first line is a URL).
//
//                  A page is drawn 256 dots wide, in the C-BIOS font made proportional (NabuAgiFont.h),
//                  headings at twice the size, with lists, quotes, rules, tables a row to a line, links and
//                  their pictures: JPEG, PNG, GIF and BMP by stb_image (Sean Barrett, public domain / MIT,
//                  stb_image.h), made smaller to fit. It is drawn once into the PSRAM; the screen shows
//                  221 lines of it at a time through NabuPic.inl, the address bar above it (webBar: buttons for back,
//                  again, home, save and leave, and the page's address) and a line about it below. With a TMS9918A, 173 lines
//                  in Graphics II: the colours as near as its 15 are, two in each 8 dots of a line (webTms*).
//
//                  Keys: up and down scroll, YES and NO (or the space bar) a screen, >>> and <<< (or TAB)
//                  choose a link, GO (RETURN) or the right arrow follows it, the left arrow (or BACKSPACE)
//                  goes back, G asks for a URL, R loads the page again, H the first, TV/NABU or ESC the menu
//                  A joystick with one button does it all: up and down scroll, right chooses a link, the button follows
//                  it, left goes back; up at the top of the page is the address bar, where the button does what is
//                  chosen. An address is typed on the keyboard, or with the joystick from the letters on the screen.
//                  (ESC while a page loads: what there is of it).
//
//                  Downloads: a link to what is not a page, a picture or text (.zip, .nabu, .dsk, .com, ...) is
//                  saved to the SD card, in the folder the browser was started from; D saves the link chosen (or,
//                  with none, the page). It goes to the card 16K at a time, so it may be bigger than the memory;
//                  a file there already is kept, the new one named name-1, name-2, ... ESC stops it.
//
//                  RetroNET on the HCCA: the UART at 0x80, its interrupts seen in the PSG's port B with
//                  the mask in port A (one at a time: sending, the transmitter is empty; receiving, a byte has
//                  come). A reply is read a line at a time, without the picture: it would take too long.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifdef NAPP_PLUGIN                                     // Built into a .nap (napp/web): napp_fw.h is the firmware.
#include "napp_fw.h"
#include <stdlib.h>
#include "drivers/NABU/NabuWeb.h"
#else
#include "Z80CPU.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <stdint.h>
#include <ctype.h>
#include <pico/stdlib.h>

#include "hardware/sync.h"
#include "hardware/timer.h"

#include "intercore.h"
#include "ESP.h"
#include "drivers/NABU/NabuPC.h"
#include "drivers/NABU/NabuConsole.h"
#include "drivers/NABU/NabuF18A.h"
#include "drivers/NABU/NabuMenu.h"
#include "drivers/NABU/NabuWeb.h"
#endif

#define PIC_COLOURS     256
#define PIC_PIX         uint8_t
#define PIC_REUSE                                       // Text has many tiles of one pattern in other colours.
#define PIC_DEFER                                       // What is seen changes in the blank (NabuPic.inl picCommit).
#define PIC_LARGE_FIRST                                 // The page scrolls (picLine), the bars above and below it do not.
#include "NabuPic.inl"
#include "NabuAgiFont.h"

#ifdef NABU_HOST
void NabuHost_Core0(void);
#endif

#define WEB_W           256
#define WEB_VIEW        wt.view                         // Lines of the page on the screen; then the status line.
#define WEB_MARGIN      4
#define WEB_MAX_H       8192                            // Lines of a page, at most.
#define WEB_PAGE_MAX    (512 * 1024)
#define WEB_IMG_FILE    (1024 * 1024)
#define WEB_IMGS        24
#define WEB_RECTS       1024
#define WEB_LINKS       512
#define WEB_ANCHORS     128
#define WEB_HIST        16
#define WEB_URL         512
#define WEB_BAR         11                              // The address bar's lines, above the page's.
#define WEB_JOY_RIGHT   0xC0                            // The joystick's (web.c: nfwJoyArrow, nfwJoyButton), told from the keys'.
#define WEB_JOY_LEFT    0xC1
#define WEB_JOY_UP      0xC2
#define WEB_JOY_DOWN    0xC3
#define WEB_JOY_FIRE    0xEF
#define WEB_HOME        "about:home"                   // The page it starts with when it has no file.
#define WEB_CHUNK       1024                            // Bytes a RetroNET read asks for.
#define WEB_DL_BUF      (16 * 1024)                     // A download: what is read before it goes to the card.
#define WEB_DL_MAX      0x7FFFFFFF

// The colours: a cube of 6 x 6 x 6, and some more.
#define C_RGB(r, g, b)  ((r) * 36 + (g) * 6 + (b))
#define C_BLACK         C_RGB(0, 0, 0)
#define C_WHITE         C_RGB(5, 5, 5)
#define C_LINK          C_RGB(0, 0, 4)
#define C_SEEN          C_RGB(3, 0, 3)
#define C_RULE          C_RGB(3, 3, 3)
#define C_HILITE        C_RGB(5, 5, 1)
#define C_BAR           C_RGB(0, 1, 2)
#define C_BARTEXT       C_RGB(5, 5, 5)
#define C_ALT           C_RGB(2, 2, 2)

static bool       webOn;
static t_Z80CPU  *webCpu;
static uint32_t   webLines, webFrames, webDrawn;
static char       webStatus[96];
static bool       webDirty;
static bool       webNote;                              // The status line has news (a download's): until a key.
static int        webSettle;                            // Frames until new palettes, if it needs them (webColours): the view has stopped changing.
static uint32_t   webHad[8];                            // The colours the palettes were made of.
static uint32_t   webErr0;                              // How far the tiles were from theirs then.
static int        webDesigns;
#ifdef NABU_HOST
// NABU_DEFER, a test's: 2, 56 writes a line (the board's speed) from 25 lines before MAME's flag on (a real VDP's comes up
// that long before its first line). 3: as version 0.5 did: as soon as they are made, no scrolling, new palettes each time.
static int        webDefer;
#else
#define webDefer            0
#endif
#ifndef NABU_HOST
static uint64_t   webT0;
#endif

// A TMS9918A: Graphics II, 256 x 192 (webTms*). Its state is in the PSRAM: SRAM is full.
#ifdef NABU_HOST
#define WT_PSRAM
#else
#define WT_PSRAM        __attribute__((section(".psram.webtms")))
#endif
static struct
{
    bool     on, dirty, addr;
    int      view;                                      // WEB_VIEW: 221 lines of the page, 173 on a TMS9918A.
    uint8_t  map[256];                                  // A colour of the page: the TMS9918A's nearest.
    uint8_t *want, *has;                                // The patterns, then the colours (WT_BYTES each).
    uint32_t same;
    uint16_t at, next;
    int      y;
#ifndef NABU_HOST
    uint64_t base, byteAt;
    uint32_t line;
#endif
} wt WT_PSRAM;

static void webLog(const char *text)
{
    debugf("NabuWeb: %s\r\n", text);
#ifdef NABU_HOST
    extern void NabuHost_Log(const char *text);
    NabuHost_Log(text);
#endif
}

static uint32_t webNowMs(void)
{
#ifdef NABU_HOST
    return (uint32_t)((uint64_t)webLines * 1000 / 15720);
#else
    return (uint32_t)((time_us_64() - webT0) / 1000);
#endif
}

bool NabuWeb_IsPage(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && (strcasecmp(dot, ".htm") == 0 || strcasecmp(dot, ".html") == 0 || strcasecmp(dot, ".url") == 0);
}

// ---------------------------------------------------------------------------
// Memory: the PSRAM from NWEB_BANK. Blocks with a header, the first that fits; free ones next to each other are
// joined when they are looked at. All is given back when a page is loaded.
// ---------------------------------------------------------------------------
typedef struct { uint32_t size, used; } t_WebBlk;      // size: with the header.
static uint8_t *webHeap, *webHeapEnd;

static void webHeapReset(void)
{
    t_WebBlk *b = (t_WebBlk *)webHeap;
    b->size = (uint32_t)(webHeapEnd - webHeap);
    b->used = 0;
}

static void *webMalloc(size_t n)
{
    size_t need = ((n + 7) & ~(size_t)7) + sizeof(t_WebBlk);
    for (uint8_t *p = webHeap; p < webHeapEnd;)
    {
        t_WebBlk *b = (t_WebBlk *)p;
        if (!b->used)
        {
            while (p + b->size < webHeapEnd && !((t_WebBlk *)(p + b->size))->used)
                b->size += ((t_WebBlk *)(p + b->size))->size;
            if (b->size >= need)
            {
                if (b->size - need >= 64)
                {
                    t_WebBlk *r = (t_WebBlk *)(p + need);
                    r->size = b->size - (uint32_t)need;
                    r->used = 0;
                    b->size = (uint32_t)need;
                }
                b->used = 1;
                return p + sizeof(t_WebBlk);
            }
        }
        p += b->size;
    }
    return NULL;
}

static void webFree(void *q)
{
    if (q != NULL)
        ((t_WebBlk *)((uint8_t *)q - sizeof(t_WebBlk)))->used = 0;
}

static void *webRealloc(void *q, size_t n)
{
    if (q == NULL)
        return webMalloc(n);
    t_WebBlk *b    = (t_WebBlk *)((uint8_t *)q - sizeof(t_WebBlk));
    size_t    have = b->size - sizeof(t_WebBlk);
    if (n <= have)
        return q;
    uint8_t *p = (uint8_t *)b;                          // The free ones after it, if they are enough.
    while (p + b->size < webHeapEnd && !((t_WebBlk *)(p + b->size))->used)
        b->size += ((t_WebBlk *)(p + b->size))->size;
    size_t need = ((n + 7) & ~(size_t)7) + sizeof(t_WebBlk);
    if (b->size >= need)
    {
        if (b->size - need >= 64)
        {
            t_WebBlk *r = (t_WebBlk *)(p + need);
            r->size = b->size - (uint32_t)need;
            r->used = 0;
            b->size = (uint32_t)need;
        }
        return q;
    }
    void *r = webMalloc(n);
    if (r != NULL)
    {
        memcpy(r, q, have);
        webFree(q);
    }
    return r;
}

static size_t webLargest(void)
{
    size_t best = 0;
    for (uint8_t *p = webHeap; p < webHeapEnd;)
    {
        t_WebBlk *b = (t_WebBlk *)p;
        if (!b->used)
        {
            while (p + b->size < webHeapEnd && !((t_WebBlk *)(p + b->size))->used)
                b->size += ((t_WebBlk *)(p + b->size))->size;
            if (b->size > best)
                best = b->size;
        }
        p += b->size;
    }
    return best;
}

// ---------------------------------------------------------------------------
// The pictures' decoder.
// ---------------------------------------------------------------------------
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_NO_SIMD
#define STBI_NO_THREAD_LOCALS
#define STBI_NO_FAILURE_STRINGS
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_GIF
#define STBI_ONLY_BMP
#define STBI_MAX_DIMENSIONS     8192
#define STBI_MALLOC(sz)         webMalloc(sz)
#define STBI_REALLOC(p, newsz)  webRealloc(p, newsz)
#define STBI_FREE(p)            webFree(p)
#define STBI_ASSERT(x)          ((void)0)
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wmisleading-indentation"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wcast-qual"
#pragma GCC diagnostic ignored "-Wtype-limits"
#pragma GCC diagnostic ignored "-Wdouble-promotion"
#pragma GCC diagnostic ignored "-Wconversion"
#include "stb_image.h"
#pragma GCC diagnostic pop

// ---------------------------------------------------------------------------
// The SD card. Only Core 0 may use it: a job for it, and wait.
// ---------------------------------------------------------------------------
enum { WJ_READ, WJ_SIZE, WJ_CREATE, WJ_APPEND };
typedef struct
{
    uint8_t   op;
    bool      ok;
    char      path[MAX_IC_FILENAME_LEN];
    uint32_t  at, len;
    uint8_t  *buf;
    int       got;
    uint32_t  id;
} t_WebJob;
static t_WebJob webJob;

static void webJobRun(void *ctx)
{
    t_WebJob *j   = ctx;
    bool      dir = false;
    if (j->op == WJ_READ)
    {
        j->got = ESP_readFileAt(j->path, j->at, j->buf, j->len);
        j->ok  = j->got >= 0;
    }
    else if (j->op == WJ_CREATE)                        // A new file, its first bytes.
        j->ok = ESP_writeFile(j->path, j->buf, (int)j->len);
    else if (j->op == WJ_APPEND)                        // More at its end, a sector at a time.
    {
        j->ok = true;
        for (uint32_t i = 0; i < j->len && j->ok; i += 512)
            j->ok = ESP_writeSector(j->path, (int)(j->at + i), j->buf + i, (int)(j->len - i < 512 ? j->len - i : 512));
    }
    else
        j->ok = ESP_fileSize(j->path, &j->len, &dir) && !dir;
    __dmb();
}

static bool webJobDo(void)
{
    t_Z80CPU *cpu = webCpu;
    for (int tries = 0; tries < 3; tries++)
    {
        t_CoreMsg msg;
        memset(&msg, 0, sizeof(msg));
        msg.type      = MSG_CORE0_JOB;
        msg.context   = &webJob;
        msg.requestId = ++webJob.id;
        msg.jobOp.fn  = webJobRun;
        msg.jobOp.ctx = &webJob;
        webJob.ok     = false;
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
            if (msg.context == &webJob && msg.requestId == webJob.id)
            {
                __dmb();
                return webJob.ok;
            }
        }
    }
    return false;
}

// A file on the card, all of it, at most max bytes. NULL: it is not there (or too big, or no memory).
static uint8_t *webReadCard(const char *path, uint32_t max, uint32_t *len)
{
    webJob.op = WJ_SIZE;
    snprintf(webJob.path, sizeof(webJob.path), "%s", path);
    if (!webJobDo() || webJob.len > max)
        return NULL;
    uint32_t n   = webJob.len;
    uint8_t *buf = webMalloc(n + 1);
    if (buf == NULL)
        return NULL;
    for (uint32_t at = 0; at < n;)
    {
        webJob.op  = WJ_READ;
        webJob.at  = at;
        webJob.buf = buf + at;
        webJob.len = n - at > 32768 ? 32768 : n - at;
        if (!webJobDo() || webJob.got <= 0)
        {
            webFree(buf);
            return NULL;
        }
        at += (uint32_t)webJob.got;
    }
    buf[n] = 0;
    *len   = n;
    return buf;
}

// ---------------------------------------------------------------------------
// RetroNET on the HCCA. One command at a time, sent and its reply read a scan line at a time (rnPoll).
// ---------------------------------------------------------------------------
enum { RN_IDLE, RN_SEND, RN_RECV, RN_DONE, RN_FAIL };
static struct
{
    uint8_t   tx[WEB_URL + 8];
    int       txLen, txAt;
    uint8_t   hdr[4];
    int       hdrNeed, hdrGot;                          // The reply's fixed part: a handle, a size, or a read's length.
    bool      isRead;                                   // Then that many bytes, to dst (dstMax of them at most).
    uint8_t  *dst;
    int       dstNeed, dstGot, dstMax;
    int       state;
    uint32_t  deadline;
    int       mask;                                     // In the PSG's port A; -1: not known.
} rn;

static void webPsgWrite(uint8_t reg, uint8_t v)
{
    Z80CPU_writePhysicalIO(webCpu, NABU_IO_PSG_ADDR, reg);
    Z80CPU_writePhysicalIO(webCpu, NABU_IO_PSG_DATA, v);
}

static uint8_t webPsgB(void)
{
    Z80CPU_writePhysicalIO(webCpu, NABU_IO_PSG_ADDR, NABU_PSG_REG_PORTB);
    return Z80CPU_readPhysicalIO(webCpu, NABU_IO_PSG_DATA);
}

static void rnMask(int m)
{
    if (rn.mask != m)
    {
        rn.mask = m;
        webPsgWrite(NABU_PSG_REG_PORTA, (uint8_t)m);
    }
}

// A command. reply: its fixed bytes; isRead: then a length (in them) and the data, to dst.
static void rnStart(const uint8_t *cmd, int len, int reply, bool isRead, uint8_t *dst, int dstMax, uint32_t ms)
{
    memcpy(rn.tx, cmd, (size_t)len);
    rn.txLen    = len;
    rn.txAt     = 0;
    rn.hdrNeed  = reply;
    rn.hdrGot   = 0;
    rn.isRead   = isRead;
    rn.dst      = dst;
    rn.dstMax   = dstMax;
    rn.dstNeed  = rn.dstGot = 0;
    rn.state    = RN_SEND;
    rn.deadline = webNowMs() + ms;
}

static void rnByte(uint8_t d)
{
    if (rn.hdrGot < rn.hdrNeed)
    {
        rn.hdr[rn.hdrGot++] = d;
        if (rn.hdrGot == rn.hdrNeed)
        {
            if (rn.isRead)
                rn.dstNeed = rn.hdr[0] | (rn.hdr[1] << 8);
            if (!rn.isRead || rn.dstNeed == 0)
                rn.state = RN_DONE;
        }
        return;
    }
    if (rn.dstGot < rn.dstMax)
        rn.dst[rn.dstGot] = d;
    rn.dstGot++;
    if (rn.dstGot >= rn.dstNeed)
    {
        if (rn.dstGot > rn.dstMax)                      // More than was asked for: what fits.
            rn.dstGot = rn.dstMax;
        rn.state = RN_DONE;
    }
}

static void rnPoll(void)
{
    if (rn.state == RN_SEND)
    {
        rnMask(NABU_INT_HCCA_TX);
        uint8_t s = webPsgB();
        if ((s & 1) && (s & 0x0E) == NABU_VEC_HCCA_TX)  // The transmitter is empty.
        {
            Z80CPU_writePhysicalIO(webCpu, NABU_IO_HCCA, rn.tx[rn.txAt++]);
            if (rn.txAt == rn.txLen)
            {
                rn.state = rn.hdrNeed > 0 ? RN_RECV : RN_DONE;
                if (rn.state == RN_RECV)
                    rnMask(NABU_INT_HCCA_RX);
            }
        }
    }
    else if (rn.state == RN_RECV)
    {
        for (int k = 0; k < 4 && rn.state == RN_RECV; k++)
        {
            uint8_t s = webPsgB();
            if (!(s & 1) || (s & 0x0E) != NABU_VEC_HCCA_RX)
                break;
            rnByte(Z80CPU_readPhysicalIO(webCpu, NABU_IO_HCCA));
            rn.deadline = webNowMs() + 10000;           // It is coming.
        }
    }
    if ((rn.state == RN_SEND || rn.state == RN_RECV) && (int32_t)(webNowMs() - rn.deadline) > 0)
        rn.state = RN_FAIL;
    if (rn.state == RN_DONE || rn.state == RN_FAIL)
        rnMask(0);                                      // No interrupt waits between commands.
}

static bool rnBusy(void)
{
    return rn.state == RN_SEND || rn.state == RN_RECV;
}

// ---------------------------------------------------------------------------
// Fetching a URL: RetroNET's open, size, reads and close, a command a frame (or the card's file, at once).
// ---------------------------------------------------------------------------
enum { F_NONE, F_OPEN, F_SIZE, F_READ, F_CLOSE, F_OK, F_FAIL, F_PROBE };
static struct
{
    int       step;
    char      url[WEB_URL];
    uint8_t   handle;
    uint32_t  size, got, max;
    uint8_t  *buf;
    const char *err;
    bool      cancel;                                   // ESC: the handle closed, and failed.
    bool      save;                                     // To the card, at path: buf has what is not there yet.
    char      path[MAX_IC_FILENAME_LEN];
    uint32_t  saved;
    bool      wifi;                                     // By WiFi (NabuWebNet.inl), and its url is where it led to.
    bool      binary;                                   // It failed as it is no page: to be saved.
    char      type[48];                                 // What the server says it is, "" not known.
} wf;
enum { L_SHOW, L_PAGE, L_IMG, L_LAYOUT, L_DL };
static int        webLoad;
static bool       webCancel;
static bool       webAdapter;                           // The network adapter has answered.

static bool webIsCard(const char *url)
{
    return strncasecmp(url, "file:", 5) == 0;
}

// The page it starts with.
static const char webHomePage[] = "<title>Web browser</title><h2>Web browser</h2>"
    "<p>To type an address press <b>G</b>, or go up to the address bar with the joystick and press its button.</p>"
    "<p>Some places with pages a NABU can show:</p><ul>"
    "<li><a href=\"http://frogfind.com/news\">FrogFind News</a>: the news</li>"
    "<li><a href=\"http://info.cern.ch/hypertext/WWW/TheProject.html\">info.cern.ch</a>: the first web site</li>"
    "<li><a href=\"http://textfiles.com/\">textfiles.com</a>: texts of the time of the BBS</li></ul>"
    "<p>A .url file on the SD card, with an address in it, opens that page from the menu. TV/NABU has the help.</p>";

#ifdef WEB_WIFI
enum { WN_BOTH, WN_WIFI, WN_HCCA };                     // The setting: WiFi then the adapter, only WiFi, only the adapter.
static int  webNetMode;
static bool webNetStart(void);
static void webNetStep(void);
#endif

// wf.url from the network adapter: it fetches it first.
static void webHccaOpen(void)
{
    size_t  n = strlen(wf.url);
    uint8_t cmd[256 + 8];
    if (n > 255)
    {
        wf.step = F_FAIL;
        wf.err  = "its address is too long for the network adapter";
        return;
    }
    cmd[0] = 0xA3;                                      // Open: the name, flags (read only), the handle (any).
    cmd[1] = (uint8_t)n;
    memcpy(&cmd[2], wf.url, n);
    cmd[2 + n] = 0;
    cmd[3 + n] = 0;
    cmd[4 + n] = 0xFF;
    rnStart(cmd, (int)n + 5, 1, false, NULL, 0, 60000);
    wf.step = F_OPEN;
}

static void webFetchStart(const char *url, uint32_t max)
{
    snprintf(wf.url, sizeof(wf.url), "%s", url);
    char *hash = strchr(wf.url, '#');
    if (hash != NULL)
        *hash = 0;
    wf.buf  = NULL;
    wf.size = wf.got = 0;
    wf.max  = max;
    wf.err  = NULL;
    wf.cancel = false;
    wf.save   = false;
    wf.saved  = 0;
    wf.wifi   = wf.binary = false;
    wf.type[0] = 0;
    if (strncasecmp(wf.url, "about:", 6) == 0)
    {
        wf.size = wf.got = sizeof(webHomePage) - 1;
        wf.buf  = webMalloc(sizeof(webHomePage));
        if (wf.buf != NULL)
            memcpy(wf.buf, webHomePage, sizeof(webHomePage));
        wf.step = wf.buf != NULL ? F_OK : F_FAIL;
        return;
    }
    if (webIsCard(wf.url))
    {
        const char *path = wf.url + 5;
        while (*path == '/')
            path++;
        wf.buf  = webReadCard(path, max, &wf.size);
        wf.got  = wf.size;
        wf.step = wf.buf != NULL ? F_OK : F_FAIL;
        wf.err  = wf.buf != NULL ? NULL : "not on the SD card";
        return;
    }
    if (strncasecmp(wf.url, "http://", 7) != 0 && strncasecmp(wf.url, "https://", 8) != 0 && strncasecmp(wf.url, "ftp://", 6) != 0)
    {
        wf.step = F_FAIL;
        wf.err  = "only http, https, ftp and file";
        return;
    }
#ifdef WEB_WIFI
    if (webNetStart())
        return;
    if (webNetMode == WN_WIFI)
    {
        wf.step = F_FAIL;
        wf.err  = "the picoZ80 has no WiFi now";
        return;
    }
#endif
    webHccaOpen();
}

// A download: what has come, to the card.
static bool webSaveSome(void)
{
    uint32_t n = wf.got - wf.saved;
    if (n == 0)
        return true;
    webJob.op  = wf.saved == 0 ? WJ_CREATE : WJ_APPEND;
    webJob.at  = wf.saved;
    webJob.len = n;
    webJob.buf = wf.buf;
    snprintf(webJob.path, sizeof(webJob.path), "%s", wf.path);
    if (!webJobDo())
        return false;
    wf.saved = wf.got;
    return true;
}

#ifdef WEB_WIFI
#include "NabuWebNet.inl"
#endif

// The next command, when the last is done. Called when no reply is coming in.
static void webFetchStep(void)
{
    uint8_t cmd[8];
#ifdef WEB_WIFI
    if (wf.wifi)
    {
        webNetStep();
        return;
    }
    if (wf.step == F_PROBE && (rn.state == RN_FAIL || rn.state == RN_DONE))
    {
        bool there = rn.state == RN_DONE && !wf.cancel;
        rn.state = RN_IDLE;
        wf.err   = wf.cancel ? "stopped" : wn.err;      // No adapter: what WiFi said.
        wf.step  = F_FAIL;
        if (there)
        {
            webAdapter = true;
            wf.err     = NULL;
            webHccaOpen();
        }
        return;
    }
#endif
    if (rn.state == RN_FAIL)
    {
        webAdapter = false;
        wf.err  = "no reply from the network adapter";
        wf.step = F_FAIL;
        rn.state = RN_IDLE;
        return;
    }
    if (rn.state != RN_DONE)
        return;
    rn.state   = RN_IDLE;
    webAdapter = true;
    if (wf.cancel && wf.step != F_CLOSE && !(wf.step == F_OPEN && rn.hdr[0] == 0xFF))
    {
        if (wf.step == F_OPEN)
            wf.handle = rn.hdr[0];
        wf.err = "stopped";
        cmd[0] = 0xA7;
        cmd[1] = wf.handle;
        rnStart(cmd, 2, 0, false, NULL, 0, 10000);
        wf.step = F_CLOSE;
        return;
    }
    switch (wf.step)
    {
    case F_OPEN:
        wf.handle = rn.hdr[0];
        if (wf.handle == 0xFF)
        {
            wf.err  = wf.cancel ? "stopped" : "the adapter could not open it";
            wf.step = F_FAIL;
            return;
        }
        cmd[0] = 0xA4;
        cmd[1] = wf.handle;
        rnStart(cmd, 2, 4, false, NULL, 0, 10000);
        wf.step = F_SIZE;
        return;
    case F_SIZE:
    {
        int32_t size = (int32_t)(rn.hdr[0] | (rn.hdr[1] << 8) | (rn.hdr[2] << 16) | ((uint32_t)rn.hdr[3] << 24));
        if (size <= 0 || (uint32_t)size > wf.max)
        {
            wf.err = size < 0 ? "the adapter could not fetch it" : size == 0 ? "it is empty" : "it is too big";
            cmd[0] = 0xA7;
            cmd[1] = wf.handle;
            rnStart(cmd, 2, 0, false, NULL, 0, 10000);
            wf.step = F_CLOSE;
            return;
        }
        wf.size = (uint32_t)size;
        wf.buf  = webMalloc((wf.save && wf.size > WEB_DL_BUF ? WEB_DL_BUF : wf.size) + 1);
        if (wf.buf == NULL)
        {
            wf.err = "no memory for it";
            cmd[0] = 0xA7;
            cmd[1] = wf.handle;
            rnStart(cmd, 2, 0, false, NULL, 0, 10000);
            wf.step = F_CLOSE;
            return;
        }
    }
        /* fall through */
    case F_READ:
        if (wf.step == F_READ)
        {
            if (rn.dstGot == 0)
                wf.size = wf.got;                       // It ended sooner.
            wf.got += (uint32_t)rn.dstGot;
        }
        if (wf.save && (wf.got - wf.saved + WEB_CHUNK > WEB_DL_BUF || wf.got >= wf.size) && !webSaveSome())
        {
            wf.err = "it could not be written to the SD card";
            cmd[0] = 0xA7;
            cmd[1] = wf.handle;
            rnStart(cmd, 2, 0, false, NULL, 0, 10000);
            wf.step = F_CLOSE;
            return;
        }
        if (wf.got < wf.size)
        {
            uint32_t n = wf.size - wf.got > WEB_CHUNK ? WEB_CHUNK : wf.size - wf.got;
            cmd[0] = 0xA5;
            cmd[1] = wf.handle;
            cmd[2] = (uint8_t)wf.got;
            cmd[3] = (uint8_t)(wf.got >> 8);
            cmd[4] = (uint8_t)(wf.got >> 16);
            cmd[5] = (uint8_t)(wf.got >> 24);
            cmd[6] = (uint8_t)n;
            cmd[7] = (uint8_t)(n >> 8);
            rnStart(cmd, 8, 2, true, wf.buf + (wf.got - wf.saved), (int)n, 10000);
            wf.step = F_READ;
            return;
        }
        cmd[0] = 0xA7;
        cmd[1] = wf.handle;
        rnStart(cmd, 2, 0, false, NULL, 0, 10000);
        wf.step = F_CLOSE;
        return;
    case F_CLOSE:
        if (wf.err != NULL)
        {
            webFree(wf.buf);
            wf.buf  = NULL;
            wf.step = F_FAIL;
            return;
        }
        if (wf.save)
        {
            webFree(wf.buf);
            wf.buf = NULL;
        }
        else
            wf.buf[wf.size] = 0;
        wf.step = F_OK;
        return;
    default:
        return;
    }
}

// ---------------------------------------------------------------------------
// URLs
// ---------------------------------------------------------------------------
// Where its path starts: after "scheme://host" or "file:".
static const char *webPathOf(const char *url)
{
    const char *p = strstr(url, "://");
    if (p != NULL)
    {
        p = strchr(p + 3, '/');
        return p != NULL ? p : url + strlen(url);
    }
    if (webIsCard(url))
        return url + 5;
    return url;
}

static bool webHasScheme(const char *s)
{
    const char *p = s;
    while (isalpha((unsigned char)*p) || *p == '+' || *p == '-' || *p == '.')
        p++;
    return p > s + 1 && *p == ':';
}

static void webResolve(const char *base, const char *rel, char *out, size_t size)
{
    char tmp[WEB_URL * 2];
    while (*rel == ' ' || *rel == '\t' || *rel == '\n' || *rel == '\r')
        rel++;
    if (webHasScheme(rel))
    {
        snprintf(out, size, "%s", rel);
        return;
    }
    if (rel[0] == '/' && rel[1] == '/')                 // //host/path
    {
        const char *c = strchr(base, ':');
        snprintf(out, size, "%.*s%s", c != NULL ? (int)(c - base + 1) : 5, c != NULL ? base : "http:", rel);
        return;
    }
    const char *path = webPathOf(base);
    int         pre  = (int)(path - base);
    if (rel[0] == 0)
    {
        snprintf(out, size, "%s", base);
        return;
    }
    if (rel[0] == '#' || rel[0] == '?')
    {
        int keep = (int)strcspn(base, rel[0] == '#' ? "#" : "?#");
        snprintf(out, size, "%.*s%s", keep, base, rel);
        return;
    }
    if (rel[0] == '/')
        snprintf(tmp, sizeof(tmp), "%.*s%s", pre, base, webIsCard(base) ? rel + 1 : rel);
    else
    {
        int dir = (int)strcspn(path, "?#");
        while (dir > 0 && path[dir - 1] != '/')
            dir--;
        snprintf(tmp, sizeof(tmp), "%.*s%.*s%s", pre, base, dir, path, rel);
    }
    // The dots: "./" goes, "x/../" goes.
    char *p  = (char *)webPathOf(tmp);
    char *q  = p + strcspn(p, "?#");
    char  rest[WEB_URL];
    snprintf(rest, sizeof(rest), "%s", q);
    *q = 0;
    char *seg[64];
    int   n = 0;
    bool  lead = *p == '/', slash = strlen(p) > 0 && p[strlen(p) - 1] == '/', trail = false;
    for (char *t = strtok(p, "/"); t != NULL && n < 64; t = strtok(NULL, "/"))
    {
        if (strcmp(t, ".") == 0)
            trail = true;
        else if (strcmp(t, "..") == 0)
        {
            if (n > 0)
                n--;
            trail = true;
        }
        else
        {
            seg[n++] = t;
            trail = false;
        }
    }
    char path2[WEB_URL];
    int  at = 0;
    path2[0] = 0;
    for (int i = 0; i < n && at < (int)sizeof(path2) - 2; i++)
        at += snprintf(path2 + at, sizeof(path2) - (size_t)at, "%s%s", i > 0 || lead ? "/" : "", seg[i]);
    if ((trail || slash || n == 0) && lead && at < (int)sizeof(path2) - 1)
        at += snprintf(path2 + at, sizeof(path2) - (size_t)at, "/");
    *p = 0;
    snprintf(out, size, "%s%s%s", tmp, path2, rest);
}

// ---------------------------------------------------------------------------
// The font: C-BIOS's, each glyph as wide as its dots.
// ---------------------------------------------------------------------------
static uint8_t webGlyphL[96], webGlyphW[96];

static void webFontInit(void)
{
    for (int c = 0; c < 96; c++)
    {
        uint8_t all = 0;
        for (int y = 0; y < 8; y++)
            all |= agiFont[c][y];
        int l = 0, r = -1;
        for (int x = 0; x < 8; x++)
            if (all & (0x80 >> x))
            {
                if (r < 0)
                    l = x;
                r = x;
            }
        webGlyphL[c] = (uint8_t)(r < 0 ? 0 : l);
        webGlyphW[c] = (uint8_t)(r < 0 ? 2 : r - l + 1);
    }
}

typedef struct
{
    uint8_t  fg;
    uint8_t  bold, big, under, mono, pre, center;
    int16_t  link;                                      // -1: none.
} t_WebStyle;

static int webCharW(int c, const t_WebStyle *st)
{
    if (st->mono)
        return 6 * (st->big ? 2 : 1);
    if (c == ' ')
        return st->big ? 6 : 3;
    int w = webGlyphW[(c < 32 || c > 127 ? '?' : c) - 32] + 1 + (st->bold ? 1 : 0);
    return st->big ? w * 2 : w;
}

// ---------------------------------------------------------------------------
// The page as it is drawn
// ---------------------------------------------------------------------------
typedef struct { int16_t x, y; uint8_t w, h; uint16_t link; } t_WebRect;
typedef struct { char *url; uint8_t *pix; uint16_t w, h; bool tried; } t_WebImg;
typedef struct { char *name; int y; } t_WebAnchor;

static uint8_t   *webSrc;                               // The page, 0 at its end.
static uint32_t   webSrcLen;
static char       webUrl[WEB_URL], webTitle[80];
static uint8_t   *webCanvas;
static int        webCanvasH, webPageH, webScroll;
static t_WebRect  webRects[WEB_RECTS];
static int        webRectN;
static char      *webLinkUrl[WEB_LINKS];
static int        webLinkN, webSel;
static t_WebImg   webImgs[WEB_IMGS];
static int        webImgN, webImgAt;
static t_WebAnchor webAnchors[WEB_ANCHORS];
static int        webAnchorN;
static uint8_t    webBg, webFg, webLinkC;
static char       webHist[WEB_HIST][WEB_URL];
static int        webHistN;
static int        webHistY[WEB_HIST], webHistSel[WEB_HIST];      // Where each page was looked at.
static int        webBackY = -1, webBackSel = -1;              // For the page Back goes to.
static char       webHome[WEB_URL];
static char       webSeen[32][48];                      // Links followed, as the ends of their URLs.
static int        webSeenN;

// A string in the page's memory.
static char *webStrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char  *p = webMalloc(n);
    if (p != NULL)
        memcpy(p, s, n);
    return p;
}

// ---------------------------------------------------------------------------
// Colours
// ---------------------------------------------------------------------------
static uint8_t webCube(int r, int g, int b)            // 0-255 each.
{
    return (uint8_t)C_RGB((r * 5 + 127) / 255, (g * 5 + 127) / 255, (b * 5 + 127) / 255);
}

static const struct { const char *name; uint32_t rgb; } webColourNames[] =
{
    { "black", 0x000000 }, { "white", 0xFFFFFF }, { "red", 0xFF0000 }, { "green", 0x008000 }, { "blue", 0x0000FF },
    { "yellow", 0xFFFF00 }, { "cyan", 0x00FFFF }, { "aqua", 0x00FFFF }, { "magenta", 0xFF00FF }, { "fuchsia", 0xFF00FF },
    { "gray", 0x808080 }, { "grey", 0x808080 }, { "silver", 0xC0C0C0 }, { "maroon", 0x800000 }, { "navy", 0x000080 },
    { "olive", 0x808000 }, { "purple", 0x800080 }, { "teal", 0x008080 }, { "lime", 0x00FF00 }, { "orange", 0xFFA500 },
};

static bool webColour(const char *s, uint8_t *out)
{
    while (*s == ' ')
        s++;
    uint32_t v = 0;
    if (*s == '#' || (strlen(s) == 6 && strspn(s, "0123456789abcdefABCDEF") == 6))
    {
        if (*s == '#')
            s++;
        int n = (int)strspn(s, "0123456789abcdefABCDEF");
        v = (uint32_t)strtoul(s, NULL, 16);
        if (n == 3)
            v = ((v & 0xF00) << 12) | ((v & 0xF00) << 8) | ((v & 0xF0) << 8) | ((v & 0xF0) << 4) | ((v & 0xF) << 4) | (v & 0xF);
        else if (n != 6)
            return false;
    }
    else
    {
        size_t i;
        for (i = 0; i < sizeof(webColourNames) / sizeof(webColourNames[0]); i++)
            if (strcasecmp(s, webColourNames[i].name) == 0)
                break;
        if (i == sizeof(webColourNames) / sizeof(webColourNames[0]))
            return false;
        v = webColourNames[i].rgb;
    }
    *out = webCube((int)(v >> 16), (int)((v >> 8) & 255), (int)(v & 255));
    return true;
}

// ---------------------------------------------------------------------------
// Text: entities and UTF-8, as ASCII.
// ---------------------------------------------------------------------------
static const struct { const char *name; uint16_t cp; } webEntities[] =
{
    { "amp", '&' }, { "lt", '<' }, { "gt", '>' }, { "quot", '"' }, { "apos", '\'' }, { "nbsp", 0xA0 }, { "copy", 0xA9 },
    { "reg", 0xAE }, { "trade", 0x2122 }, { "mdash", 0x2014 }, { "ndash", 0x2013 }, { "hellip", 0x2026 }, { "laquo", 0xAB },
    { "raquo", 0xBB }, { "lsquo", 0x2018 }, { "rsquo", 0x2019 }, { "ldquo", 0x201C }, { "rdquo", 0x201D }, { "bull", 0x2022 },
    { "middot", 0xB7 }, { "deg", 0xB0 }, { "times", 0xD7 }, { "pound", 0xA3 }, { "euro", 0x20AC }, { "eacute", 0xE9 },
    { "egrave", 0xE8 }, { "aacute", 0xE1 }, { "agrave", 0xE0 }, { "ouml", 0xF6 }, { "uuml", 0xFC }, { "auml", 0xE4 },
    { "szlig", 0xDF }, { "ccedil", 0xE7 }, { "ntilde", 0xF1 }, { "shy", 0xAD }, { "zwj", 0x200D }, { "zwnj", 0x200C },
};

// Latin-1's letters, as the ASCII ones they are like (from A0).
static const char webLatin[] = " !cL$Y|S\"Ca<--R-o+23'uP.,1o>423?AAAAAAACEEEEIIIIDNOOOOOxOUUUUYPsaaaaaaaceeeeiiiidnooooo/ouuuuypy";

static int webAscii(uint32_t cp)
{
    if (cp == 0xA0)
        return 0xA0;                                    // A space that does not break.
    if (cp < 0x80)
        return (int)cp;
    if (cp <= 0xFF)
        return webLatin[cp - 0xA0];
    switch (cp)
    {
    case 0x2018: case 0x2019: case 0x201A: case 0x2032: return '\'';
    case 0x201C: case 0x201D: case 0x201E: case 0x2033: return '"';
    case 0x2013: case 0x2014: case 0x2212: return '-';
    case 0x2022: case 0x2027: return '*';
    case 0x2026: return '.';
    case 0x2122: return 'T';
    case 0x20AC: return 'E';
    case 0x200B: case 0x200C: case 0x200D: case 0xFEFF: case 0xAD: return -1;
    default: return '?';
    }
}

// The next character of text at *pp (an entity, or UTF-8). -1: none (one that is not shown).
static int webNextChar(const uint8_t **pp, const uint8_t *end)
{
    const uint8_t *p = *pp;
    uint32_t       cp = *p++;
    if (cp == '&')
    {
        const uint8_t *q = p;
        while (q < end && q - p < 10 && (isalnum(*q) || *q == '#'))
            q++;
        if (q < end && *q == ';' && q > p)
        {
            char name[12];
            snprintf(name, sizeof(name), "%.*s", (int)(q - p), (const char *)p);
            uint32_t v = 0;
            if (name[0] == '#')
                v = (uint32_t)(name[1] == 'x' || name[1] == 'X' ? strtoul(name + 2, NULL, 16) : strtoul(name + 1, NULL, 10));
            else
                for (size_t i = 0; i < sizeof(webEntities) / sizeof(webEntities[0]); i++)
                    if (strcmp(name, webEntities[i].name) == 0)
                        v = webEntities[i].cp;
            if (v != 0)
            {
                *pp = q + 1;
                return webAscii(v);
            }
        }
        *pp = p;
        return '&';
    }
    if (cp >= 0xC0 && cp < 0xF8)
    {
        int n = cp >= 0xF0 ? 3 : cp >= 0xE0 ? 2 : 1;
        uint32_t v = cp & (0x3F >> n);
        int i;
        for (i = 0; i < n && p < end && (p[i] & 0xC0) == 0x80; i++)
            v = (v << 6) | (p[i] & 0x3F);
        if (i == n)
        {
            *pp = p + n;
            return webAscii(v);
        }
    }
    *pp = p;
    return webAscii(cp);                                // Latin-1, if it was not UTF-8.
}

// ---------------------------------------------------------------------------
// Tags
// ---------------------------------------------------------------------------
// The value of an attribute of the tag between a and b (after its name), or false.
static bool webAttr(const uint8_t *a, const uint8_t *b, const char *name, char *out, size_t size)
{
    size_t nl = strlen(name);
    const uint8_t *p = a;
    while (p < b)
    {
        while (p < b && (isspace(*p) || *p == '/'))
            p++;
        const uint8_t *n = p;
        while (p < b && !isspace(*p) && *p != '=' && *p != '>' && *p != '/')
            p++;
        size_t len = (size_t)(p - n);
        while (p < b && isspace(*p))
            p++;
        const uint8_t *v = NULL, *ve = NULL;
        if (p < b && *p == '=')
        {
            p++;
            while (p < b && isspace(*p))
                p++;
            if (p < b && (*p == '"' || *p == '\''))
            {
                uint8_t q = *p++;
                v = p;
                while (p < b && *p != q)
                    p++;
                ve = p;
                if (p < b)
                    p++;
            }
            else
            {
                v = p;
                while (p < b && !isspace(*p) && *p != '>')
                    p++;
                ve = p;
            }
        }
        if (len == nl && strncasecmp((const char *)n, name, nl) == 0)
        {
            size_t k = 0;
            for (const uint8_t *s = v; s != NULL && s < ve && k + 1 < size;)
            {
                int c = webNextChar(&s, ve);
                if (c > 0)
                    out[k++] = (char)(c == 0xA0 ? ' ' : c);
            }
            out[k] = 0;
            return true;
        }
        if (len == 0 && p < b)
            p++;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Layout: the page's lines, measured (draw false) or drawn into the canvas.
// ---------------------------------------------------------------------------
#define WEB_ITEMS       96
#define WEB_LINETEXT    1024
enum { WI_TEXT, WI_IMG, WI_BULLET };
typedef struct
{
    uint8_t     kind;
    int16_t     x, w, h;
    uint16_t    off, len;
    t_WebStyle  st;
    int16_t     img;
} t_WebItem;

static struct
{
    bool        draw;
    int         y, x, left, right, gap;                 // gap: blank lines above, so far.
    t_WebItem   item[WEB_ITEMS];
    int         items;
    char        text[WEB_LINETEXT];
    int         textN;
    bool        space;                                  // Text has had white space since the last word.
    t_WebStyle  st;
    struct { uint8_t tag; t_WebStyle st; } stack[32];
    int         depth;
    struct { bool ordered; int n; } list[8];
    int         lists;
    int         cell;                                   // Cells in this row of a table, so far.
    char        word[256];
    int         wordN;
    bool        center;
} wl;

static void webPix(int x, int y, uint8_t c)
{
    if (wl.draw && x >= 0 && x < WEB_W && y >= 0 && y < webCanvasH)
        webCanvas[y * WEB_W + x] = c;
}

static void webGlyph(int x, int y, int c, const t_WebStyle *st, uint8_t fg)
{
    if (c == 0xA0)
        c = ' ';
    const uint8_t *g = agiFont[(c < 32 || c > 127 ? '?' : c) - 32];
    int l = st->mono ? 0 : webGlyphL[(c < 32 || c > 127 ? '?' : c) - 32];
    int w = st->mono ? 6 : webGlyphW[(c < 32 || c > 127 ? '?' : c) - 32];
    int s = st->big ? 2 : 1;
    for (int r = 0; r < 8; r++)
        for (int k = 0; k < w; k++)
            if (g[r] & (0x80 >> (l + k)))
                for (int dy = 0; dy < s; dy++)
                    for (int dx = 0; dx < s * (st->bold ? 2 : 1); dx++)
                        webPix(x + k * s + dx, y + r * s + dy, fg);
}

static void webAddRect(int x, int y, int w, int h, int link)
{
    if (link < 0 || webRectN >= WEB_RECTS || w <= 0)
        return;
    if (webRectN > 0)                                   // Next to the last of this link on the line: one.
    {
        t_WebRect *r = &webRects[webRectN - 1];
        if (r->link == link && r->y == y && r->h == h && r->x + r->w >= x - 6 && x + w - r->x < 256)
        {
            r->w = (uint8_t)(x + w - r->x);
            return;
        }
    }
    webRects[webRectN++] = (t_WebRect){ (int16_t)x, (int16_t)y, (uint8_t)(w > 255 ? 255 : w), (uint8_t)h, (uint16_t)link };
}

static bool webSeenLink(int link)
{
    if (link < 0 || link >= webLinkN || webLinkUrl[link] == NULL)
        return false;
    const char *u = webLinkUrl[link];
    size_t      n = strlen(u);
    const char *tail = n > 47 ? u + n - 47 : u;
    for (int i = 0; i < webSeenN; i++)
        if (strcmp(webSeen[i], tail) == 0)
            return true;
    return false;
}

static void webFlush(void)
{
    if (wl.items == 0)
        return;
    int h = 0;
    for (int i = 0; i < wl.items; i++)
        if (wl.item[i].h > h)
            h = wl.item[i].h;
    int dx = 0;
    if (wl.center)
    {
        int last = wl.item[wl.items - 1].x + wl.item[wl.items - 1].w;
        dx = (wl.right - last) / 2;
        if (dx < 0)
            dx = 0;
    }
    if (wl.y + h > WEB_MAX_H)
        h = WEB_MAX_H - wl.y > 0 ? WEB_MAX_H - wl.y : 0;
    for (int i = 0; i < wl.items; i++)
    {
        t_WebItem *it = &wl.item[i];
        int        top = wl.y + h - it->h, x = it->x + dx;
        if (it->kind == WI_TEXT)
        {
            uint8_t fg = it->st.link >= 0 ? (webSeenLink(it->st.link) ? C_SEEN : webLinkC) : it->st.fg;
            int     cx = x;
            for (int k = 0; k < it->len; k++)
            {
                int c = (uint8_t)wl.text[it->off + k];
                if (wl.draw && c != ' ' && c != 0xA0)
                    webGlyph(cx, top, c, &it->st, fg);
                cx += webCharW(c == 0xA0 ? ' ' : c, &it->st);
            }
            if (wl.draw && (it->st.under || it->st.link >= 0))
                for (int k = x; k < cx; k++)
                    webPix(k, top + (it->st.big ? 15 : 7), fg);
            webAddRect(x, top, cx - x, it->h, it->st.link);
        }
        else if (it->kind == WI_IMG)
        {
            t_WebImg *im = &webImgs[it->img];
            if (wl.draw)
                for (int r = 0; r < it->h && top + r < webCanvasH; r++)
                    for (int k = 0; k < it->w; k++)
                        webPix(x + k, top + r, im->pix[r * im->w + k]);
            if (it->st.link >= 0)
            {
                webAddRect(x, top, it->w, it->h, it->st.link);
                if (wl.draw)                            // A linked picture has a frame.
                    for (int k = 0; k < it->w; k++)
                    {
                        webPix(x + k, top, webLinkC);
                        webPix(x + k, top + it->h - 1, webLinkC);
                    }
            }
        }
        else if (it->kind == WI_BULLET && wl.draw)
        {
            for (int r = 3; r < 6; r++)
                for (int k = 1; k < 4; k++)
                    webPix(x + k, top + r, it->st.fg);
        }
    }
    wl.y    += h;
    wl.items = 0;
    wl.textN = 0;
    wl.x     = wl.left;
    wl.gap   = 0;
}

// Blank lines between blocks: so many, not more if there are some already.
static void webBlock(int gap)
{
    webFlush();
    if (wl.y > 4 && wl.gap < gap)
    {
        wl.y  += gap - wl.gap;
        wl.gap = gap;
    }
    wl.x     = wl.left;
    wl.space = false;
}

static t_WebItem *webItem(int kind, int w, int h)
{
    if (wl.items >= WEB_ITEMS)
        webFlush();
    t_WebItem *it = &wl.item[wl.items++];
    it->kind = (uint8_t)kind;
    it->x    = (int16_t)wl.x;
    it->w    = (int16_t)w;
    it->h    = (int16_t)h;
    it->st   = wl.st;
    it->img  = -1;
    it->off  = it->len = 0;
    return it;
}

// A word (no white space in it), with a space before it if there was some.
static void webWord(const char *s, int n)
{
    if (n <= 0)
        return;
    int lineH = wl.st.big ? 16 : 8;
    int sp    = wl.space && wl.items > 0 ? webCharW(' ', &wl.st) : 0;
    int w     = 0;
    bool punct = true;                                  // Only punctuation: ". , ; : ! ? ) ]".
    for (int i = 0; i < n; i++)
    {
        w += webCharW((uint8_t)s[i] == 0xA0 ? ' ' : (uint8_t)s[i], &wl.st);
        punct = punct && strchr(".,;:!?)]'\"", s[i]) != NULL;
    }
    // Glued to the word before it (after a link, say): into the margin rather than on a line of its own.
    int right = wl.right + (!wl.space && wl.items > 0 && punct && w <= WEB_MARGIN + 2 ? WEB_MARGIN : 0);
    if (wl.x + sp + w > right && wl.items > 0 && !wl.st.pre)
    {
        webFlush();
        sp = 0;
    }
    while (n > 0)                                       // Longer than a line: in pieces.
    {
        int k = n, pw = w;
        if (wl.x + sp + w > right && !wl.st.pre)
        {
            k  = 0;
            pw = 0;
            while (k < n && wl.x + sp + pw + webCharW((uint8_t)s[k], &wl.st) <= right)
                pw += webCharW((uint8_t)s[k++], &wl.st);
            if (k == 0)
            {
                if (wl.items > 0)
                {
                    webFlush();
                    sp = 0;
                    continue;
                }
                pw = webCharW((uint8_t)s[0], &wl.st);
                k  = 1;
            }
        }
        if (wl.textN + k > WEB_LINETEXT)
        {
            webFlush();
            sp = 0;
        }
        wl.x += sp;
        t_WebItem *it = webItem(WI_TEXT, pw, lineH);
        it->off = (uint16_t)wl.textN;
        it->len = (uint16_t)k;
        memcpy(wl.text + wl.textN, s, (size_t)k);
        wl.textN += k;
        wl.x     += pw;
        s += k;
        n -= k;
        w -= pw;
        sp = 0;
        if (n > 0)
            webFlush();
    }
    wl.space = false;
}

static void webWordEnd(void)
{
    webWord(wl.word, wl.wordN);
    wl.wordN = 0;
}

// Tags by number.
enum
{
    T_NONE, T_A, T_B, T_STRONG, T_I, T_EM, T_U, T_FONT, T_TT, T_CODE, T_BIG, T_SMALL, T_SPAN, T_CITE, T_VAR, T_KBD,
    T_SAMP, T_MARK, T_INS, T_DEL, T_S, T_STRIKE, T_SUB, T_SUP, T_LABEL, T_ABBR,
    T_INLINE_END,
    T_P, T_DIV, T_H1, T_H2, T_H3, T_H4, T_H5, T_H6, T_UL, T_OL, T_LI, T_DL, T_DT, T_DD, T_BLOCKQUOTE, T_PRE, T_TABLE,
    T_TR, T_TD, T_TH, T_HR, T_BR, T_CENTER, T_FORM, T_IMG, T_TITLE, T_SCRIPT, T_STYLE, T_HEAD, T_BODY, T_NOSCRIPT,
    T_SECTION, T_ARTICLE, T_HEADER, T_FOOTER, T_NAV, T_MAIN, T_ASIDE, T_FIGURE, T_FIGCAPTION, T_ADDRESS, T_CAPTION,
    T_INPUT, T_BUTTON, T_SELECT, T_TEXTAREA, T_OPTION, T_SVG, T_IFRAME, T_OBJECT, T_TEMPLATE, T_HTML, T_THEAD,
    T_TBODY, T_TFOOT, T_DETAILS, T_SUMMARY, T_MENU, T_DIR, T_LEGEND, T_FIELDSET, T_CANVAS, T_VIDEO, T_AUDIO, T_MAP,
};
static const char *const webTagNames[] =
{
    "", "a", "b", "strong", "i", "em", "u", "font", "tt", "code", "big", "small", "span", "cite", "var", "kbd",
    "samp", "mark", "ins", "del", "s", "strike", "sub", "sup", "label", "abbr",
    "",
    "p", "div", "h1", "h2", "h3", "h4", "h5", "h6", "ul", "ol", "li", "dl", "dt", "dd", "blockquote", "pre", "table",
    "tr", "td", "th", "hr", "br", "center", "form", "img", "title", "script", "style", "head", "body", "noscript",
    "section", "article", "header", "footer", "nav", "main", "aside", "figure", "figcaption", "address", "caption",
    "input", "button", "select", "textarea", "option", "svg", "iframe", "object", "template", "html", "thead",
    "tbody", "tfoot", "details", "summary", "menu", "dir", "legend", "fieldset", "canvas", "video", "audio", "map",
};

static int webTagId(const char *name)
{
    for (int i = 1; i < (int)(sizeof(webTagNames) / sizeof(webTagNames[0])); i++)
        if (webTagNames[i][0] != 0 && strcmp(name, webTagNames[i]) == 0)
            return i;
    return T_NONE;
}

static void webPush(int tag)
{
    if (wl.depth < 32)
    {
        wl.stack[wl.depth].tag = (uint8_t)tag;
        wl.stack[wl.depth].st  = wl.st;
        wl.depth++;
    }
}

static void webPop(int tag)
{
    for (int i = wl.depth - 1; i >= 0; i--)
        if (wl.stack[i].tag == tag)
        {
            wl.st    = wl.stack[i].st;
            wl.depth = i;
            return;
        }
}

static int webImgFind(const char *url)
{
    for (int i = 0; i < webImgN; i++)
        if (strcmp(webImgs[i].url, url) == 0)
            return i;
    return -1;
}

static void webAnchor(const char *name)
{
    if (name[0] == 0 || webAnchorN >= WEB_ANCHORS || wl.draw)
        return;
    char *s = webStrdup(name);
    if (s != NULL)
        webAnchors[webAnchorN++] = (t_WebAnchor){ s, wl.y };
}

static void webInlineText(const char *s)                // Text a tag stands for: [alt], a button's.
{
    for (const char *p = s; *p;)
    {
        if (*p == ' ')
        {
            webWordEnd();
            wl.space = true;
            p++;
            continue;
        }
        if (wl.wordN < (int)sizeof(wl.word))
            wl.word[wl.wordN++] = *p;
        p++;
    }
    webWordEnd();
}

static void webTag(int tag, bool end, const uint8_t *a, const uint8_t *b)
{
    char v[WEB_URL];
    webWordEnd();
    if (!end && webAttr(a, b, "id", v, sizeof(v)))
        webAnchor(v);
    switch (tag)
    {
    case T_A:
        if (end)
        {
            webPop(T_A);
            break;
        }
        if (webAttr(a, b, "name", v, sizeof(v)))
            webAnchor(v);
        webPush(T_A);
        if (webAttr(a, b, "href", v, sizeof(v)) && v[0] != 0 && strncasecmp(v, "javascript:", 11) != 0)
        {
            if (!wl.draw && webLinkN < WEB_LINKS)
            {
                char abs[WEB_URL];
                webResolve(webUrl, v, abs, sizeof(abs));
                webLinkUrl[webLinkN] = webStrdup(abs);
                wl.st.link = (int16_t)webLinkN++;
            }
            else if (wl.draw && webLinkN < WEB_LINKS)
                wl.st.link = (int16_t)webLinkN++;
        }
        break;
    case T_B: case T_STRONG: case T_TH:
        if (tag == T_TH)
            goto cell;
        if (end)
            webPop(tag);
        else
        {
            webPush(tag);
            wl.st.bold = 1;
        }
        break;
    case T_I: case T_EM: case T_CITE: case T_VAR: case T_U: case T_INS: case T_MARK:
        if (end)
            webPop(tag);
        else
        {
            webPush(tag);
            if (tag == T_U || tag == T_INS)
                wl.st.under = 1;
            else if (wl.st.link < 0)
                wl.st.fg = tag == T_MARK ? C_RGB(4, 2, 0) : C_RGB(1, 2, 1);      // Italics: a colour of their own.
        }
        break;
    case T_TT: case T_CODE: case T_KBD: case T_SAMP:
        if (end)
            webPop(tag);
        else
        {
            webPush(tag);
            wl.st.mono = 1;
        }
        break;
    case T_FONT:
        if (end)
            webPop(T_FONT);
        else
        {
            webPush(T_FONT);
            if (webAttr(a, b, "color", v, sizeof(v)))
                webColour(v, &wl.st.fg);
        }
        break;
    case T_BIG: case T_SMALL: case T_SPAN: case T_DEL: case T_S: case T_STRIKE: case T_SUB: case T_SUP: case T_LABEL: case T_ABBR:
        if (end)
            webPop(tag);
        else
            webPush(tag);
        break;
    case T_H1: case T_H2: case T_H3: case T_H4: case T_H5: case T_H6:
        webBlock(tag <= T_H2 ? 8 : 6);
        if (end)
        {
            webPop(tag);
            wl.center = wl.st.center;
            break;
        }
        webPush(tag);
        wl.st.bold = 1;
        wl.st.big  = tag <= T_H2;
        if (tag == T_H1 || tag == T_H2)
            wl.st.bold = 0;
        if (webAttr(a, b, "align", v, sizeof(v)))
            wl.center = strcasecmp(v, "center") == 0;
        break;
    case T_P: case T_DIV: case T_SECTION: case T_ARTICLE: case T_HEADER: case T_FOOTER: case T_NAV: case T_MAIN:
    case T_ASIDE: case T_FIGURE: case T_FIGCAPTION: case T_ADDRESS: case T_CAPTION: case T_CENTER: case T_FORM:
    case T_DETAILS: case T_SUMMARY: case T_FIELDSET: case T_LEGEND:
        webBlock(tag == T_P ? 6 : tag == T_DIV || tag == T_SPAN ? 0 : 2);
        if (end)
        {
            webPop(tag);
            wl.center = wl.st.center;
            break;
        }
        webPush(tag);
        if (tag == T_CENTER || (webAttr(a, b, "align", v, sizeof(v)) && strcasecmp(v, "center") == 0))
            wl.st.center = 1;
        else if (webAttr(a, b, "align", v, sizeof(v)))
            wl.st.center = 0;
        wl.center = wl.st.center;
        break;
    case T_UL: case T_OL: case T_MENU: case T_DIR: case T_DL: case T_BLOCKQUOTE:
        webBlock(wl.lists == 0 ? 4 : 0);
        if (end)
        {
            if (tag != T_BLOCKQUOTE && tag != T_DL && wl.lists > 0)
                wl.lists--;
            if (tag != T_DL)
                wl.left -= 12;
            if (wl.left < WEB_MARGIN)
                wl.left = WEB_MARGIN;
            if (tag == T_BLOCKQUOTE)
                wl.right += 8;
            wl.x = wl.left;
            break;
        }
        if (tag != T_BLOCKQUOTE && tag != T_DL && wl.lists < 8)
        {
            wl.list[wl.lists].ordered = tag == T_OL;
            wl.list[wl.lists].n = 0;
            if (tag == T_OL && webAttr(a, b, "start", v, sizeof(v)))
                wl.list[wl.lists].n = atoi(v) - 1;
            wl.lists++;
        }
        if (tag != T_DL && wl.left < 96)
            wl.left += 12;
        if (tag == T_BLOCKQUOTE)
            wl.right -= 8;
        wl.x = wl.left;
        break;
    case T_LI:
        if (end)
        {
            webFlush();
            break;
        }
        webBlock(0);
        if (wl.lists > 0 && wl.list[wl.lists - 1].ordered)
        {
            char num[12];
            snprintf(num, sizeof(num), "%d.", ++wl.list[wl.lists - 1].n);
            t_WebStyle keep = wl.st;
            wl.st.big = 0;
            wl.st.link = -1;
            int w = 0;
            for (char *c = num; *c; c++)
                w += webCharW(*c, &wl.st);
            wl.x = wl.left - w - 2;
            webWord(num, (int)strlen(num));
            wl.st = keep;
            wl.x  = wl.left;
        }
        else
        {
            wl.x = wl.left - 7;
            t_WebItem *it = webItem(WI_BULLET, 5, 8);
            it->st.fg = wl.st.fg;
            wl.x = wl.left;
        }
        wl.space = false;
        break;
    case T_DT:
        webBlock(end ? 0 : 2);
        break;
    case T_DD:
        webBlock(0);
        if (end)
            wl.left -= 12;
        else
            wl.left += 12;
        if (wl.left < WEB_MARGIN)
            wl.left = WEB_MARGIN;
        wl.x = wl.left;
        break;
    case T_PRE:
        webBlock(4);
        if (end)
            webPop(T_PRE);
        else
        {
            webPush(T_PRE);
            wl.st.pre = wl.st.mono = 1;
        }
        break;
    case T_TABLE:
        webBlock(4);
        break;
    case T_TR:
        webBlock(0);
        wl.cell = 0;
        break;
    case T_TD:
    cell:
        if (end)
        {
            webWordEnd();
            if (tag == T_TH)
                webPop(T_TH);
            break;
        }
        webWordEnd();
        if (wl.cell++ > 0 && wl.items > 0)
            wl.x += 8;
        wl.space = false;
        if (tag == T_TH)
        {
            webPush(T_TH);
            wl.st.bold = 1;
        }
        break;
    case T_HR:
        webBlock(4);
        if (wl.draw)
            for (int x = wl.left; x < wl.right; x++)
            {
                webPix(x, wl.y + 1, C_RULE);
                webPix(x, wl.y + 2, C_RGB(4, 4, 4));
            }
        wl.y  += 4;
        wl.gap = 0;
        webBlock(4);
        break;
    case T_BR:
        if (end)
            break;
        webWordEnd();
        if (wl.items == 0)
        {
            wl.y += wl.st.big ? 16 : 8;
            wl.gap = 0;
        }
        else
            webFlush();
        wl.space = false;
        break;
    case T_IMG:
    {
        char src[WEB_URL], abs[WEB_URL], alt[80];
        int  i = -1;
        if (webAttr(a, b, "src", src, sizeof(src)))
        {
            webResolve(webUrl, src, abs, sizeof(abs));
            i = webImgFind(abs);
        }
        if (i >= 0 && webImgs[i].pix != NULL)
        {
            t_WebImg *im = &webImgs[i];
            int sp = wl.space && wl.items > 0 ? 3 : 0;
            if (wl.x + sp + im->w > wl.right && wl.items > 0)
            {
                webFlush();
                sp = 0;
            }
            wl.x += sp;
            t_WebItem *it = webItem(WI_IMG, im->w, im->h);
            it->img = (int16_t)i;
            wl.x += im->w;
            wl.space = false;
        }
        else if (webAttr(a, b, "alt", alt, sizeof(alt)) && alt[0] != 0)
        {
            char t[84];
            snprintf(t, sizeof(t), "[%s]", alt);
            uint8_t keep = wl.st.fg;
            if (wl.st.link < 0)
                wl.st.fg = C_ALT;
            webInlineText(t);
            wl.st.fg = keep;
        }
        break;
    }
    case T_INPUT:
    {
        char type[16] = "text", val[64] = "";
        webAttr(a, b, "type", type, sizeof(type));
        if (strcasecmp(type, "hidden") == 0)
            break;
        if (!webAttr(a, b, "value", val, sizeof(val)))
            webAttr(a, b, "placeholder", val, sizeof(val));
        char t[72];
        snprintf(t, sizeof(t), strcasecmp(type, "submit") == 0 || strcasecmp(type, "button") == 0 ? "[%s]" : "[%s___]", val);
        webInlineText(t);
        break;
    }
    case T_BODY:
        if (!end)
        {
            if (webAttr(a, b, "bgcolor", v, sizeof(v)))
                webColour(v, &webBg);
            if (webAttr(a, b, "text", v, sizeof(v)) && webColour(v, &webFg))
                wl.st.fg = webFg;
            if (webAttr(a, b, "link", v, sizeof(v)))
                webColour(v, &webLinkC);
        }
        break;
    default:
        break;
    }
}

// The text of a page, whose tags are between < and >.
static void webLayout(bool draw)
{
    memset(&wl, 0, sizeof(wl));
    wl.draw     = draw;
    wl.left     = WEB_MARGIN;
    wl.right    = WEB_W - WEB_MARGIN;
    wl.x        = wl.left;
    wl.y        = 4;
    wl.st.fg    = webFg;
    wl.st.link  = -1;
    webRectN    = 0;
    if (!draw)
    {
        webLinkN   = 0;
        webAnchorN = 0;
        webTitle[0] = 0;
    }
    else
        webLinkN = 0;
    const uint8_t *p = webSrc, *end = webSrc + webSrcLen;
    while (p < end && wl.y < WEB_MAX_H)
    {
        if (*p == '<' && p + 1 < end && (isalpha(p[1]) || p[1] == '/' || p[1] == '!' || p[1] == '?'))
        {
            if (p + 3 < end && memcmp(p, "<!--", 4) == 0)
            {
                const uint8_t *q = (const uint8_t *)strstr((const char *)p + 4, "-->");
                p = q != NULL ? q + 3 : end;
                continue;
            }
            if (p[1] == '!' || p[1] == '?')
            {
                while (p < end && *p != '>')
                    p++;
                p++;
                continue;
            }
            bool closing = p[1] == '/';
            const uint8_t *n = p + (closing ? 2 : 1);
            char name[16];
            int  k = 0;
            while (n < end && (isalnum(*n) || *n == '-' || *n == ':') && k < 15)
                name[k++] = (char)tolower(*n++);
            name[k] = 0;
            const uint8_t *a = n, *q = n;
            uint8_t quote = 0;
            while (q < end && (quote || *q != '>'))
            {
                if (quote ? *q == quote : (*q == '"' || *q == '\''))
                    quote = quote ? 0 : *q;
                q++;
            }
            int tag = webTagId(name);
            p = q < end ? q + 1 : end;
            if (!closing && (tag == T_SCRIPT || tag == T_STYLE || tag == T_TITLE || tag == T_TEXTAREA || tag == T_SVG ||
                             tag == T_SELECT || tag == T_TEMPLATE || tag == T_IFRAME || tag == T_OBJECT ||
                             tag == T_CANVAS || tag == T_VIDEO || tag == T_AUDIO || tag == T_BUTTON))
            {
                // What is in them is not shown (the title is the status line's; a button, its text).
                char close[24];
                snprintf(close, sizeof(close), "</%s", name);
                const uint8_t *e = p;
                size_t cl = strlen(close);
                while (e < end && !(e[0] == '<' && e + cl <= end && strncasecmp((const char *)e, close, cl) == 0))
                    e++;
                if (tag == T_HEAD)                      // Its title, and on with what follows.
                {
                    const uint8_t *t = p;
                    while (t + 7 < e && strncasecmp((const char *)t, "<title", 6) != 0)
                        t++;
                    if (t + 7 < e)
                    {
                        while (t < e && *t != '>')
                            t++;
                        p = t;
                    }
                    continue;
                }
                if ((tag == T_TITLE && !draw) || tag == T_BUTTON || tag == T_TEXTAREA)
                {
                    char buf[80];
                    int  bn = 0;
                    bool sp = false;
                    for (const uint8_t *s = p; s < e && bn < 78;)
                    {
                        if (*s == '<')
                        {
                            while (s < e && *s != '>')
                                s++;
                            s++;
                            continue;
                        }
                        int c = webNextChar(&s, e);
                        if (c < 0)
                            continue;
                        if (c == 0xA0 || isspace(c))
                        {
                            sp = bn > 0;
                            continue;
                        }
                        if (sp)
                            buf[bn++] = ' ';
                        sp = false;
                        buf[bn++] = (char)c;
                    }
                    buf[bn] = 0;
                    if (tag == T_TITLE)
                        snprintf(webTitle, sizeof(webTitle), "%s", buf);
                    else
                    {
                        char t[84];
                        snprintf(t, sizeof(t), "[%s]", buf);
                        webInlineText(t);
                    }
                }
                while (e < end && *e != '>')
                    e++;
                p = e < end ? e + 1 : end;
                continue;
            }
            webTag(tag, closing, a, q);
            continue;
        }
        int c = webNextChar(&p, end);
        if (c < 0)
            continue;
        if (wl.st.pre)
        {
            if (c == '\r')
                continue;
            if (c == '\n')
            {
                webWordEnd();
                if (wl.items == 0)
                {
                    wl.y  += 8;
                    wl.gap = 0;
                }
                else
                    webFlush();
                continue;
            }
            if (c == '\t')
            {
                webWordEnd();
                int col = (wl.x - wl.left) / 6;
                wl.x = wl.left + ((col / 8) + 1) * 8 * 6;
                continue;
            }
            if (c == ' ')
            {
                webWordEnd();
                wl.x += 6;
                continue;
            }
        }
        else if (c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f')
        {
            webWordEnd();
            wl.space = true;
            continue;
        }
        if (wl.wordN >= (int)sizeof(wl.word))
            webWordEnd();
        wl.word[wl.wordN++] = (char)c;
    }
    webWordEnd();
    webFlush();
    webPageH = wl.y + 8;
    if (webPageH > WEB_MAX_H)
        webPageH = WEB_MAX_H;
}

// The pictures' URLs, from their tags.
static void webFindImages(void)
{
    webImgN = 0;
    const char *p = (const char *)webSrc;
    while (webImgN < WEB_IMGS && (p = strchr(p, '<')) != NULL)
    {
        p++;
        if (strncasecmp(p, "!--", 3) == 0)
        {
            const char *q = strstr(p, "-->");
            if (q == NULL)
                break;
            p = q + 3;
            continue;
        }
        if (strncasecmp(p, "img", 3) != 0 || !isspace((unsigned char)p[3]))
            continue;
        const char *e = strchr(p, '>');
        if (e == NULL)
            break;
        char src[WEB_URL], abs[WEB_URL];
        if (webAttr((const uint8_t *)p + 3, (const uint8_t *)e, "src", src, sizeof(src)) && src[0] != 0 &&
            strncasecmp(src, "data:", 5) != 0)
        {
            webResolve(webUrl, src, abs, sizeof(abs));
            if (webImgFind(abs) < 0)
            {
                char *u = webStrdup(abs);
                if (u == NULL)
                    break;
                webImgs[webImgN++] = (t_WebImg){ u, NULL, 0, 0, false };
            }
        }
        p = e;
    }
}

// A picture fetched: decoded, made as small as it has to be, in the cube's colours.
static void webImageDecode(t_WebImg *im, const uint8_t *data, uint32_t len)
{
    int w, h, n;
    if (!stbi_info_from_memory(data, (int)len, &w, &h, &n) || w <= 0 || h <= 0)
        return;
    if ((size_t)w * (size_t)h * 4 + 65536 > webLargest())
        return;                                         // Too big for the memory.
    uint8_t *rgba = stbi_load_from_memory(data, (int)len, &w, &h, &n, 4);
    if (rgba == NULL)
        return;
    int tw = w, th = h, maxW = WEB_W - 2 * WEB_MARGIN, maxH = WEB_VIEW - 8;
    if (tw > maxW)
    {
        th = (int)((int64_t)th * maxW / tw);
        tw = maxW;
    }
    if (th > maxH)
    {
        tw = (int)((int64_t)tw * maxH / th);
        th = maxH;
    }
    if (tw < 1)
        tw = 1;
    if (th < 1)
        th = 1;
    im->pix = webMalloc((size_t)tw * th);
    if (im->pix == NULL)
    {
        stbi_image_free(rgba);
        return;
    }
    int br = webBg / 36 * 51, bgc = webBg / 6 % 6 * 51, bb = webBg % 6 * 51;
    for (int y = 0; y < th; y++)
    {
        int y0 = (int)((int64_t)y * h / th), y1 = (int)((int64_t)(y + 1) * h / th);
        if (y1 <= y0)
            y1 = y0 + 1;
        for (int x = 0; x < tw; x++)
        {
            int x0 = (int)((int64_t)x * w / tw), x1 = (int)((int64_t)(x + 1) * w / tw);
            if (x1 <= x0)
                x1 = x0 + 1;
            uint32_t r = 0, g = 0, b = 0, a = 0, cnt = 0;
            for (int yy = y0; yy < y1; yy += (y1 - y0 > 4 ? (y1 - y0) / 4 : 1))
                for (int xx = x0; xx < x1; xx += (x1 - x0 > 4 ? (x1 - x0) / 4 : 1))
                {
                    const uint8_t *s = rgba + ((size_t)yy * w + xx) * 4;
                    r += s[0];
                    g += s[1];
                    b += s[2];
                    a += s[3];
                    cnt++;
                }
            r /= cnt;
            g /= cnt;
            b /= cnt;
            a /= cnt;
            r = (r * a + (uint32_t)br * (255 - a)) / 255;   // On the page's colour.
            g = (g * a + (uint32_t)bgc * (255 - a)) / 255;
            b = (b * a + (uint32_t)bb * (255 - a)) / 255;
            im->pix[y * tw + x] = webCube((int)r, (int)g, (int)b);
        }
    }
    im->w = (uint16_t)tw;
    im->h = (uint16_t)th;
    stbi_image_free(rgba);
}

// ---------------------------------------------------------------------------
// Loading a page: the page, its pictures, then it is drawn.
// ---------------------------------------------------------------------------
static char       webNext[WEB_URL];                     // What is being loaded.
static char       webAfter[WEB_URL];                    // To be saved, when the page is back.
static const char webErrPage[] = "<title>Not loaded</title><h2>Not loaded</h2><p>%s</p><p>%s</p><p>Press the left arrow to go back.</p>";

// Why it was not loaded: the adapter's reason, then what WiFi's was.
static const char *webWhy(void)
{
    static char s[200];
    snprintf(s, sizeof(s), "%s", wf.err != NULL ? wf.err : "");
#ifdef WEB_WIFI
    if (!wf.wifi && wn.err[0] != 0 && wf.err != wn.err)
        snprintf(s, sizeof(s), "WiFi: %s.</p><p>Network adapter: %s", wn.err, wf.err != NULL ? wf.err : "");
#endif
    return s;
}

// Loading so much of so much, if that is known.
static void webProgress(const char *what)
{
    char s[sizeof(webStatus)];
    if (wf.step != F_READ)
        return;
    if (wf.size > 0)
        snprintf(s, sizeof(s), "%s %luK of %luK", what, (unsigned long)(wf.got / 1024), (unsigned long)((wf.size + 1023) / 1024));
    else
        snprintf(s, sizeof(s), "%s %luK", what, (unsigned long)(wf.got / 1024));
    if (strcmp(s, webStatus) != 0)
    {
        strcpy(webStatus, s);
        webDirty = true;
    }
}

static bool webIsHtml(const char *url, const uint8_t *buf, uint32_t len)
{
    if (strstr(wf.type, "html") != NULL)                // The server says so.
        return true;
    if (strcmp(wf.type, "text/plain") == 0)
        return false;
    const char *path = webPathOf(url);
    const char *dot  = strrchr(path, '.');
    if (dot != NULL && strchr(dot, '/') == NULL)
    {
        if (strncasecmp(dot, ".htm", 4) == 0 || strncasecmp(dot, ".php", 4) == 0 || strncasecmp(dot, ".asp", 4) == 0)
            return true;
        if (strncasecmp(dot, ".txt", 4) == 0)
            return false;
    }
    for (uint32_t i = 0; i < len && i < 512; i++)
        if (buf[i] == '<')
            return true;
        else if (!isspace(buf[i]))
            return false;
    return false;
}

static bool webIsImage(const char *url)
{
    if (strncmp(wf.type, "image/", 6) == 0)
        return true;
    const char *dot = strrchr(webPathOf(url), '.');
    return dot != NULL && (strncasecmp(dot, ".jpg", 4) == 0 || strncasecmp(dot, ".jpeg", 5) == 0 || strncasecmp(dot, ".png", 4) == 0 ||
                           strncasecmp(dot, ".gif", 4) == 0 || strncasecmp(dot, ".bmp", 4) == 0);
}

// A page fetched as http://host/dir may really be http://host/dir/: the server redirects, the adapter follows it
// and does not say so. Then what is relative to it was looked for a folder up. If page looks like that (its last
// part has no dot, no query) and url is in that folder up, out is url as it would be with the slash.
static bool webSlashed(const char *page, const char *url, char *out, size_t size)
{
    if (webIsCard(page) || strpbrk(page, "?#") != NULL)
        return false;
    const char *path = webPathOf(page);
    const char *last = strrchr(path, '/');
    if (last == NULL || last[1] == 0 || strchr(last, '.') != NULL)
        return false;
    size_t dir = (size_t)(last + 1 - page), n = strlen(page);
    if (strncmp(url, page, dir) != 0 || (strncmp(url, page, n) == 0 && url[n] == '/'))
        return false;
    return (size_t)snprintf(out, size, "%s/%s", page, url + dir) < size;
}

static int  webSlash;                                   // This page's slash: 0 not known, 1 it has one, -1 not.
static bool webSlashTry, webPageTry;                    // Trying the picture, or the page, with it.

// What to save, not to show: not a page, text or a picture (by its name's end; D saves any).
static bool webIsDownload(const char *url)
{
    if (webIsCard(url))
        return false;
    const char *path = webPathOf(url);
    size_t      end  = strcspn(path, "?#");
    const char *dot  = NULL;
    for (const char *c = path; c < path + end; c++)
        if (*c == '.')
            dot = c;
        else if (*c == '/')
            dot = NULL;
    if (dot == NULL)
        return false;
    static const char *const show[] = { "htm", "html", "shtml", "xhtml", "php", "php3", "asp", "aspx", "jsp", "cgi", "pl",
                                        "txt", "text", "md", "xml", "jpg", "jpeg", "png", "gif", "bmp", "url" };
    size_t n = (size_t)(path + end - dot - 1);
    for (size_t i = 0; i < sizeof(show) / sizeof(show[0]); i++)
        if (strlen(show[i]) == n && strncasecmp(dot + 1, show[i], n) == 0)
            return false;
    return true;
}

static int      webBarSel = -1;                         // The address bar's button chosen, -1: the page has the keys.
static int8_t   webHeld;                                // Up (-1) or down (1) held.
static uint32_t webHeldAt, webHeldN;
static char webDir[MAX_IC_FILENAME_LEN];                // Where downloads go: the folder the browser started from.

static int webHex(int c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

// Save url to the card: a name from its last part, one not there yet.
static void webDownload(const char *url)
{
    if (webIsCard(url) || strncasecmp(url, "about:", 6) == 0)
    {
        snprintf(webStatus, sizeof(webStatus), webIsCard(url) ? "That is on the SD card already" : "That page is the browser's own");
        webNote  = true;
        webDirty = true;
        return;
    }
    const char *path = webPathOf(url);
    size_t      end  = strcspn(path, "?#");
    const char *last = path;
    for (const char *c = path; c < path + end; c++)
        if (*c == '/')
            last = c + 1;
    char   name[64];
    size_t room = sizeof(webDir) - strlen(webDir) - 8, max = room < sizeof(name) - 1 ? room : sizeof(name) - 1;
    size_t n = 0;
    for (const char *c = last; c < path + end && n < max; c++)
    {
        int ch = (uint8_t)*c;
        if (ch == '%' && c + 2 < path + end && webHex(c[1]) >= 0 && webHex(c[2]) >= 0)
        {
            ch = webHex(c[1]) * 16 + webHex(c[2]);
            c += 2;
        }
        name[n++] = isalnum(ch) || strchr(".-_+()! ", ch) != NULL ? (char)ch : '_';
    }
    name[n] = 0;
    while (n > 0 && (name[n - 1] == '.' || name[n - 1] == ' '))
        name[--n] = 0;
    if (n == 0 || name[0] == '.')
        snprintf(name, sizeof(name), "%s", n == 0 ? "download.htm" : "download");
    // One not there yet: name, name-1, name-2, ...
    char *dot = strrchr(name, '.');
    int   stem = dot != NULL && dot != name ? (int)(dot - name) : (int)strlen(name);
    for (int i = 0; i < 100; i++)
    {
        if (i == 0)
            snprintf(wf.path, sizeof(wf.path), "%s%s", webDir, name);
        else
            snprintf(wf.path, sizeof(wf.path), "%s%.*s-%d%s", webDir, stem, name, i, name + stem);
        webJob.op = WJ_SIZE;
        snprintf(webJob.path, sizeof(webJob.path), "%s", wf.path);
        if (!webJobDo())
            break;
    }
    char where[MAX_IC_FILENAME_LEN];
    snprintf(where, sizeof(where), "%s", wf.path);
    webLoad   = L_DL;
    webFetchStart(url, WEB_DL_MAX);
    snprintf(wf.path, sizeof(wf.path), "%s", where);
    wf.save   = true;
    webCancel = false;
    const char *base = strrchr(wf.path, '/');
    snprintf(webStatus, sizeof(webStatus), "Saving %s", base != NULL ? base + 1 : wf.path);
    webDirty = true;
    char log[WEB_URL + MAX_IC_FILENAME_LEN + 16];
    snprintf(log, sizeof(log), "saving %s to %s", url, wf.path);
    webLog(log);
}

static void webBack(void);
static void webMadePage(const char *fmt, const char *a, const char *b);

static void webGo(const char *url, bool remember)
{
    if (remember && webUrl[0] != 0 && strcmp(webUrl, url) != 0)
    {
        if (webHistN == WEB_HIST)
        {
            memmove(webHist[0], webHist[1], sizeof(webHist[0]) * (WEB_HIST - 1));
            memmove(webHistY, webHistY + 1, sizeof(webHistY[0]) * (WEB_HIST - 1));
            memmove(webHistSel, webHistSel + 1, sizeof(webHistSel[0]) * (WEB_HIST - 1));
            webHistN--;
        }
        webHistY[webHistN]   = webScroll;
        webHistSel[webHistN] = webSel;
        snprintf(webHist[webHistN++], WEB_URL, "%s", webUrl);
    }
    if (remember)
        webBackY = webBackSel = -1;
    snprintf(webNext, sizeof(webNext), "%s", url);
    webHeapReset();
    webSrc     = NULL;
    webCanvas  = NULL;
    webImgN    = 0;
    webImgAt   = 0;
    webLinkN   = 0;
    webRectN   = 0;
    webAnchorN = 0;
    webSel     = -1;
    webCancel  = false;
    webSlash   = 0;
    webSlashTry = webPageTry = false;
    snprintf(webStatus, sizeof(webStatus), "Loading %s", url);
    webDirty = true;
    webBarSel = -1;
    webHeld   = 0;
    webLoad   = L_PAGE;
    webFetchStart(url, WEB_PAGE_MAX);
}

// A page made here: the error's, or one for a picture or for text.
static void webMadePage(const char *fmt, const char *a, const char *b)
{
    size_t n = strlen(fmt) + strlen(a) * 2 + strlen(b) * 2 + 64;
    char  *s = webMalloc(n);
    if (s == NULL)
        return;
    snprintf(s, n, fmt, a, b);
    webSrc    = (uint8_t *)s;
    webSrcLen = (uint32_t)strlen(s);
}

static void webDoLayout(void)
{
    webBg    = C_WHITE;
    webFg    = C_BLACK;
    webLinkC = C_LINK;
    webLayout(false);                                   // Measured: how long, its links, its anchors, its colours.
    int h = webPageH < WEB_VIEW ? WEB_VIEW : webPageH;
    while (h > WEB_VIEW && (webCanvas = webMalloc((size_t)WEB_W * h)) == NULL)
        h -= 256;
    if (webCanvas == NULL)
        webCanvas = webMalloc((size_t)WEB_W * h);
    webCanvasH = webCanvas != NULL ? h : 0;
    if (webCanvas != NULL)
        memset(webCanvas, webBg, (size_t)WEB_W * webCanvasH);
    int links = webLinkN;
    webLayout(true);
    webLinkN = links;
    webPageH = webCanvasH;
    webScroll = 0;
    const char *hash = strchr(webUrl, '#');
    if (hash != NULL)
        for (int i = 0; i < webAnchorN; i++)
            if (strcmp(webAnchors[i].name, hash + 1) == 0)
                webScroll = webAnchors[i].y;
    int sel = -1;
    if (webBackY >= 0)                                  // Back: where it was.
    {
        webScroll = webBackY;
        sel       = webBackSel < webLinkN ? webBackSel : -1;
        webBackY  = webBackSel = -1;
    }
    if (webScroll > webPageH - WEB_VIEW)
        webScroll = webPageH - WEB_VIEW;
    if (webScroll < 0)
        webScroll = 0;
    webSel = sel;
    snprintf(webStatus, sizeof(webStatus), "%s", webTitle[0] ? webTitle : webUrl);
    webDirty = true;
    webDrawn++;
    char log[WEB_URL + 80];
    int  ok = 0;
    for (int i = 0; i < webImgN; i++)
        ok += webImgs[i].pix != NULL;
    snprintf(log, sizeof(log), "page %s: %d lines, %d links, %d of %d pictures", webUrl, webPageH, webLinkN, ok, webImgN);
    webLog(log);
}

// One step of loading, when no reply is coming in.
static void webLoadStep(void)
{
    if (webLoad == L_PAGE)
    {
        webFetchStep();
        webProgress("Loading");
        if (wf.step != F_OK && wf.step != F_FAIL)
            return;
        if (wf.wifi && !wf.binary)                      // Where it led to, with the place in the page asked for.
        {
            const char *hash = strchr(webNext, '#');
            char        place[64];
            snprintf(place, sizeof(place), "%s", hash != NULL ? hash : "");
            snprintf(webNext, sizeof(webNext), "%s%s", wf.url, place);
            webPageTry = true;                          // No slash to be guessed.
            webSlash   = -1;
        }
        if (wf.step == F_FAIL && wf.binary && !webCancel)       // Not a page: the last one again, then it is saved.
        {
            snprintf(webAfter, sizeof(webAfter), "%s", wf.url);
            if (webHistN > 0)
            {
                webBack();
                return;
            }
            snprintf(webUrl, sizeof(webUrl), "%s", webNext);
            webMadePage("<title>%s</title><p>It is not a page: it is saved to the SD card.</p>%s", webNext, "");
            webLoad = L_LAYOUT;
            return;
        }
        if (wf.step == F_FAIL && webCancel && webHistN > 0)     // Stopped: the last page again.
        {
            webCancel = false;
            webBack();
            return;
        }
        char alt[WEB_URL];
        if (wf.step == F_FAIL && !webPageTry && !webCancel && webHistN > 0 &&
            webSlashed(webHist[webHistN - 1], webNext, alt, sizeof(alt)))
        {
            webPageTry = true;
            snprintf(webNext, sizeof(webNext), "%s", alt);
            webFetchStart(alt, WEB_PAGE_MAX);
            return;
        }
        snprintf(webUrl, sizeof(webUrl), "%s", webNext);
        if (wf.step == F_FAIL)
        {
            char log[WEB_URL + 64];
            snprintf(log, sizeof(log), "%s: %s", webNext, wf.err ? wf.err : "failed");
            webLog(log);
            webMadePage(webErrPage, webNext, webWhy());
            webLoad = L_LAYOUT;
            return;
        }
        if (webIsImage(webUrl) && !webIsHtml(webUrl, wf.buf, wf.size))
        {
            t_WebImg *im = &webImgs[0];
            *im = (t_WebImg){ webStrdup(webUrl), NULL, 0, 0, true };
            webImgN = 1;
            webImageDecode(im, wf.buf, wf.size);
            webFree(wf.buf);
            webMadePage("<title>%s</title><center><img src=\"%s\"></center>", webUrl, webUrl);
            webLoad = L_LAYOUT;
            return;
        }
        if (!webIsHtml(webUrl, wf.buf, wf.size))
        {
            // Text: in a <pre>, its < and & as they are.
            uint32_t extra = 0;
            for (uint32_t i = 0; i < wf.size; i++)
                extra += wf.buf[i] == '<' ? 3 : wf.buf[i] == '&' ? 4 : 0;
            char *s = webMalloc(wf.size + extra + 16);
            if (s != NULL)
            {
                char *d = s + sprintf(s, "<pre>");
                for (uint32_t i = 0; i < wf.size; i++)
                    d += wf.buf[i] == '<' ? sprintf(d, "&lt;") : wf.buf[i] == '&' ? sprintf(d, "&amp;") : (*d = (char)wf.buf[i], 1);
                *d = 0;
                webFree(wf.buf);
                webSrc    = (uint8_t *)s;
                webSrcLen = (uint32_t)(d - s);
            }
            else
            {
                webSrc    = wf.buf;
                webSrcLen = wf.size;
            }
            webLoad = L_LAYOUT;
            return;
        }
        webSrc    = wf.buf;
        webSrcLen = wf.size;
        webFindImages();
        webImgAt  = 0;
        webLoad   = webImgN > 0 ? L_IMG : L_LAYOUT;
        if (webLoad == L_IMG)
            webFetchStart(webImgs[0].url, WEB_IMG_FILE);
        return;
    }
    if (webLoad == L_DL)
    {
        webFetchStep();
        const char *base = strrchr(wf.path, '/');
        base = base != NULL ? base + 1 : wf.path;
        char what[MAX_IC_FILENAME_LEN + 12];
        snprintf(what, sizeof(what), "Saving %s:", base);
        webProgress(what);
        if (wf.step != F_OK && wf.step != F_FAIL)
            return;
        char log[MAX_IC_FILENAME_LEN + 64];
        if (wf.step == F_OK)
        {
            snprintf(webStatus, sizeof(webStatus), "Saved %s (%luK)", wf.path, (unsigned long)((wf.size + 1023) / 1024));
            snprintf(log, sizeof(log), "saved %s: %lu bytes", wf.path, (unsigned long)wf.size);
        }
        else
        {
            if (wf.saved > 0)
                snprintf(webStatus, sizeof(webStatus), "Stopped: %s has %luK of it", base, (unsigned long)(wf.saved / 1024));
            else
                snprintf(webStatus, sizeof(webStatus), "Not saved: %s", wf.err ? wf.err : "failed");
            snprintf(log, sizeof(log), "not saved %s: %s, %lu bytes", wf.path, wf.err ? wf.err : "failed", (unsigned long)wf.saved);
        }
        webLog(log);
        webCancel = false;
        webLoad   = L_SHOW;
        webNote   = true;
        webDirty  = true;
        return;
    }
    if (webLoad == L_IMG)
    {
        webFetchStep();
        char what[40];
        snprintf(what, sizeof(what), "Picture %d of %d:", webImgAt + 1, webImgN);
        webProgress(what);
        if (wf.step != F_OK && wf.step != F_FAIL)
            return;
        t_WebImg *im = &webImgs[webImgAt];
        im->tried = true;
        char alt[WEB_URL];
        if (webSlashTry)                                // With the slash: then the page has one.
        {
            webSlashTry = false;
            webSlash    = wf.step == F_OK ? 1 : -1;
            if (webSlash > 0)
            {
                char page[WEB_URL];
                snprintf(page, sizeof(page), "%s", webUrl);
                for (int i = 0; i < webImgN; i++)
                    if (webSlashed(page, webImgs[i].url, alt, sizeof(alt)))
                        webImgs[i].url = webStrdup(alt);
                snprintf(webUrl, sizeof(webUrl), "%s/", page);
                char log[WEB_URL + 32];
                snprintf(log, sizeof(log), "page is %s", webUrl);
                webLog(log);
            }
        }
        else if (wf.step == F_FAIL && webSlash == 0 && !webCancel && webSlashed(webUrl, im->url, alt, sizeof(alt)))
        {
            webSlashTry = true;
            webFetchStart(alt, WEB_IMG_FILE);
            return;
        }
        if (wf.step == F_OK)
        {
            webImageDecode(im, wf.buf, wf.size);
            webFree(wf.buf);
        }
        if (++webImgAt < webImgN && !webCancel)
            webFetchStart(webImgs[webImgAt].url, WEB_IMG_FILE);
        else
            webLoad = L_LAYOUT;
        return;
    }
    if (webLoad == L_LAYOUT)
    {
        webDoLayout();
        webLoad = L_SHOW;
        if (webAfter[0] != 0)
        {
            char url[WEB_URL];
            snprintf(url, sizeof(url), "%s", webAfter);
            webAfter[0] = 0;
            webDownload(url);
        }
    }
}

// ---------------------------------------------------------------------------
// The screen: the page's lines from webScroll, the link chosen, the status line.
// ---------------------------------------------------------------------------
static void webText(int x, int y, const char *s, uint8_t fg, int maxX)
{
    t_WebStyle st = { 0 };
    st.link = -1;
    bool keep = wl.draw;
    for (; *s && x < maxX; s++)
    {
        int c = (uint8_t)*s;
        int w = webCharW(c, &st);
        if (x + w > maxX)
            break;
        const uint8_t *g = agiFont[(c < 32 || c > 127 ? '?' : c) - 32];
        int l = webGlyphL[(c < 32 || c > 127 ? '?' : c) - 32];
        for (int r = 0; r < 8; r++)
            for (int k = 0; k < webGlyphW[(c < 32 || c > 127 ? '?' : c) - 32]; k++)
                if (c != ' ' && (g[r] & (0x80 >> (l + k))))
                    picBuf[y + r][x + k] = fg;
        x += w;
    }
    wl.draw = keep;
}

#include "NabuWebBar.inl"

// The view has stopped changing. Are the palettes to be made again? They are if it has colours that were not there, or is
// further from its own than then: to make them sends every tile again.
static bool webColours(void)
{
    uint32_t now[8] = { 0 };
    bool     more = false;
    for (int y = 0; y < PIC_LINES; y++)
        for (int x = 0; x < WEB_W; x++)
            now[picBuf[y][x] >> 5] |= 1u << (picBuf[y][x] & 31);
    for (int i = 0; i < 8; i++)
        more |= (now[i] & ~webHad[i]) != 0;
    if (!more && picErr <= webErr0 + webErr0 / 4 + 2000)
        return false;
    memcpy(webHad, now, sizeof(now));
    return true;
}

static void webView(void)
{
    webSettle = 6;
    for (int y = 0; y < WEB_VIEW && !wt.on && webDefer != 3; y++)   // The F18A scrolls the page: its tiles stay the same.
        picLine[WEB_BAR + y].v = (int16_t)(240 + WEB_BAR + y + webScroll % 240);   // 240: never one piece with the bars.
    webBar();
    for (int y = 0; y < WEB_VIEW; y++)
    {
        int py = webScroll + y;
        if (webCanvas != NULL && py < webCanvasH)
            memcpy(picBuf[WEB_BAR + y], webCanvas + (size_t)py * WEB_W, WEB_W);
        else
            memset(picBuf[WEB_BAR + y], webCanvas != NULL ? webBg : C_WHITE, WEB_W);
    }
    if (webSel >= 0)
        for (int i = 0; i < webRectN; i++)
        {
            t_WebRect *r = &webRects[i];
            if (r->link != webSel)
                continue;
            for (int y = r->y; y < r->y + r->h; y++)
            {
                int sy = y - webScroll;
                if (sy < 0 || sy >= WEB_VIEW)
                    continue;
                for (int x = r->x; x < r->x + r->w && x < WEB_W; x++)
                    if (picBuf[WEB_BAR + sy][x] == webBg)
                        picBuf[WEB_BAR + sy][x] = C_HILITE;
            }
        }
    if (webPrompt && webPad)
        webPadDraw();
    for (int y = WEB_BAR + WEB_VIEW; y < 240; y++)
        memset(picBuf[y], C_BAR, WEB_W);
    static int was;                                     // Another part of the page: its colours at once, not seen wrong first.
    if (!wt.on && abs(webScroll - was) > WEB_VIEW / 2 && webDefer != 3 && webColours())
    {
        picDesign = true;
        picWait   = 0;
    }
    was = webScroll;
    char line[WEB_URL + 16];
    if (webPrompt)
        snprintf(line, sizeof(line), "%s", webPad ? "Button: type it. Go: load it. Esc: not now" : "GO: load it. ESC: not now. Down: letters here");
    else if (webBarSel >= 0 && webLoad == L_SHOW && !webNote)
        webBarSays(line, sizeof(line));
    else if (webLoad == L_SHOW && !webNote && webSel >= 0 && webSel < webLinkN && webLinkUrl[webSel] != NULL)
        snprintf(line, sizeof(line), "%s", webLinkUrl[webSel]);
    else
        snprintf(line, sizeof(line), "%s", webStatus);
    webText(2, WEB_BAR + WEB_VIEW, line, C_BARTEXT, WEB_W - 2);
    webDirty = false;
}

// ---------------------------------------------------------------------------
// Keys
// ---------------------------------------------------------------------------

static void webScrollBy(int d)
{
    int max = webPageH - WEB_VIEW;
    webScroll += d;
    if (webScroll > max)
        webScroll = max;
    if (webScroll < 0)
        webScroll = 0;
    webDirty = true;
}

static int webRectOf(int link)
{
    for (int i = 0; i < webRectN; i++)
        if (webRects[i].link == link)
            return i;
    return -1;
}

// The next link (dir 1) or the last (-1): from the one chosen if it is on the screen, else from the screen.
static void webChoose(int dir)
{
    int at = webSel >= 0 ? webRectOf(webSel) : -1;
    if (at >= 0 && (webRects[at].y + webRects[at].h <= webScroll || webRects[at].y >= webScroll + WEB_VIEW))
        at = -1;
    int i;
    if (at < 0)
    {
        for (i = dir > 0 ? 0 : webRectN - 1; i >= 0 && i < webRectN; i += dir)
            if (webRects[i].y >= webScroll && webRects[i].y + webRects[i].h <= webScroll + WEB_VIEW)
                break;
    }
    else
    {
        for (i = at + dir; i >= 0 && i < webRectN; i += dir)
            if (webRects[i].link != webSel && (dir > 0 || webRectOf(webRects[i].link) == i))
                break;
    }
    if (i < 0 || i >= webRectN)
    {
        webScrollBy(dir * (WEB_VIEW - 16));
        return;
    }
    webSel = webRects[i].link;
    if (webRects[i].y < webScroll)
        webScrollBy(webRects[i].y - webScroll - 8);
    else if (webRects[i].y + webRects[i].h > webScroll + WEB_VIEW)
        webScrollBy(webRects[i].y + webRects[i].h - webScroll - WEB_VIEW + 8);
    webDirty = true;
}

static void webFollow(void)
{
    if (webSel < 0 || webSel >= webLinkN || webLinkUrl[webSel] == NULL)
        return;
    char url[WEB_URL];
    snprintf(url, sizeof(url), "%s", webLinkUrl[webSel]);
    size_t n = strlen(url);
    snprintf(webSeen[webSeenN % 32], sizeof(webSeen[0]), "%s", n > 47 ? url + n - 47 : url);
    webSeenN = webSeenN < 32 ? webSeenN + 1 : 32;
    // Only another place on this page: no loading.
    const char *hash = strchr(url, '#');
    if (hash != NULL && strncmp(url, webUrl, (size_t)(hash - url)) == 0 && strcspn(webUrl, "#") == (size_t)(hash - url))
    {
        for (int i = 0; i < webAnchorN; i++)
            if (strcmp(webAnchors[i].name, hash + 1) == 0)
            {
                webScroll = 0;
                webScrollBy(webAnchors[i].y);
            }
        webSel = -1;
        return;
    }
    if (webIsDownload(url))
        webDownload(url);
    else
        webGo(url, true);
}

static void webBack(void)
{
    if (webHistN == 0)
        return;
    char url[WEB_URL];
    snprintf(url, sizeof(url), "%s", webHist[--webHistN]);
    webBackY   = webHistY[webHistN];
    webBackSel = webHistSel[webHistN];
    webGo(url, false);
}

static void webLeave(t_Z80CPU *cpu)
{
#ifdef WEB_WIFI
    webNetClose();
#endif
    NabuMenu_Return(cpu);
}

static void webSaveThis(void)                           // The link chosen, or the page.
{
    webDownload(webSel >= 0 && webSel < webLinkN && webLinkUrl[webSel] != NULL ? webLinkUrl[webSel] : webUrl);
}

// What a button of the address bar does.
static void webBarDo(t_Z80CPU *cpu, bool joy)
{
    switch (webBarSel)
    {
    case B_BACK:  webBack(); break;
    case B_AGAIN: webGo(webUrl, false); break;
    case B_HOME:  webGo(webHome, true); break;
    case B_URL:   webEdit(joy); break;
    case B_SAVE:  webBarSel = -1; webSaveThis(); break;
    default:      webLeave(cpu); break;
    }
}

static void webKeys(t_Z80CPU *cpu)
{
    for (;;)
    {
        int b = NabuConsole_Key();
        if (b < 0)
            break;
        bool joy = (b >= WEB_JOY_RIGHT && b <= WEB_JOY_DOWN) || b == WEB_JOY_FIRE;
        if (b == WEB_JOY_FIRE)
            b = '\r';
        else if (joy || (b >= WEB_JOY_RIGHT + 0x10 && b <= WEB_JOY_DOWN + 0x10))
            b += 0x20;                                  // The arrows' codes, pressed or let go.
        if (webPrompt)
        {
            if (webEditKey(b, joy))                     // An address to go to.
            {
                char url[WEB_URL];
                if (strstr(webTyped, "://") != NULL || webIsCard(webTyped) || strncasecmp(webTyped, "about:", 6) == 0)
                    snprintf(url, sizeof(url), "%s", webTyped);
                else
                    snprintf(url, sizeof(url), "http://%.*s", WEB_URL - 8, webTyped);
                if (webIsDownload(url))
                    webDownload(url);
                else
                    webGo(url, true);
            }
            webDirty = true;
            continue;
        }
        if (webBarSel >= 0 && webLoad == L_SHOW)
        {
            bool mine = true;
            if (b == 0xE0 || b == '\t' || b == 0xE4)
                webBarSel = webBarSel < B_N - 1 ? webBarSel + 1 : 0;
            else if (b == 0xE1 || b == 0xE5)
                webBarSel = webBarSel > 0 ? webBarSel - 1 : B_N - 1;
            else if (b == 0xE3 || b == 0x1B)
                webBarSel = -1;
            else if (b == '\r' || b == '\n')
                webBarDo(cpu, joy);
            else
                mine = b == 0xE2;
            if (mine)
            {
                if (b != '\r' && b != '\n')
                    webNote = false;
                webDirty = true;
                continue;
            }
        }
        if (b == 0xEA || (b == 0x1B && webLoad == L_SHOW))
        {
            webLeave(cpu);
            return;
        }
        if (webLoad != L_SHOW)
        {
            if ((b == 0x1B || b == 0xE1) && (webLoad == L_IMG || webLoad == L_PAGE || webLoad == L_DL))  // What there is: no more pictures, no page, part of a file.
            {
                webCancel = true;
                wf.cancel = true;
            }
            continue;
        }
        if (webNote && (b < 0x80 || (b >= 0xE0 && b < 0xF0)))  // Read (a key, not the keyboard's own news): the link again.
        {
            webNote  = false;
            webDirty = true;
        }
        switch (b)
        {
        case 0xE2:
            if (webScroll == 0)                                   // At the top: the address bar.
            {
                webBarSel = B_URL;
                webDirty  = true;
                break;
            }
            webScrollBy(-16);
            webHeld   = -1;
            webHeldN  = 0;
            webHeldAt = webNowMs() + 400;
            break;
        case 0xE3: webScrollBy(16); webHeld = 1; webHeldN = 0; webHeldAt = webNowMs() + 400; break;
        case 0xF2: case 0xF3: webHeld = 0; break;
        case 0xE6: webScrollBy(-(WEB_VIEW - 16)); break;          // NO
        case 0xE7: case ' ': webScrollBy(WEB_VIEW - 16); break;   // YES
        case 0xE4: case '\t': webChoose(1); break;                // >>>
        case 0xE5: webChoose(-1); break;                          // <<<
        case '\r': case '\n': case 0xE0:
            if ((joy && b == 0xE0) || webSel < 0)                 // The joystick's right, or none chosen yet: the next link.
                webChoose(1);
            else
                webFollow();
            break;
        case 0xE1: case 0x7F: case 8: webBack(); break;
        case 'g': case 'G': case '/':
            webEdit(false);
            webDirty = true;
            break;
        case 'r': case 'R': webGo(webUrl, false); break;
        case 'h': case 'H': webGo(webHome, true); break;
        case 'd': case 'D': webSaveThis(); break;
        default: break;
        }
    }
    if (webPrompt && webPad && webPadHeld != 0 && (int32_t)(webNowMs() - webHeldAt) >= 0)
    {
        webEditKey(webPadHeld, true);
        webHeldAt = webNowMs() + 120;
        webDirty  = true;
    }
    if (webHeld != 0 && (int32_t)(webNowMs() - webHeldAt) >= 0)
    {
        webScrollBy(webHeld * (webHeldN < 24 ? 8 : webHeldN < 60 ? 24 : 80));    // Faster after a while.
        webHeldN++;
        webHeldAt = webNowMs() + 50;
    }
}

// ---------------------------------------------------------------------------
// A TMS9918A: the page's 184 lines and the status line in Graphics II, each colour the nearest of its 15, two in
// each 8 dots of a line (those most of them are; any other the nearer of the two). Only the bytes that changed go
// to it, one every 8 microseconds, as in NabuA26.c.
// ---------------------------------------------------------------------------
#define WT_BYTES        6144
#define WT_US           8
#define WT_PER_LINE     7                               // In the DLL: bytes a scan line.

static const uint8_t webTmsRgb[16][3] = { { 0, 0, 0 }, { 0, 0, 0 }, { 33, 200, 66 }, { 94, 220, 120 }, { 84, 85, 237 }, { 125, 118, 252 },
    { 212, 82, 77 }, { 66, 235, 245 }, { 252, 85, 84 }, { 255, 121, 120 }, { 212, 193, 84 }, { 230, 206, 128 }, { 33, 176, 59 },
    { 201, 91, 186 }, { 204, 204, 204 }, { 255, 255, 255 } };

static int webTmsDist(int r, int g, int b, int c)
{
    int dr = r - webTmsRgb[c][0], dg = g - webTmsRgb[c][1], db = b - webTmsRgb[c][2];
    return 3 * dr * dr + 4 * dg * dg + 2 * db * db;
}

static void webTmsBuild(void)
{
    for (int y = 0; y < 192; y++)
    {
        for (int cx = 0; cx < 32; cx++)
        {
            const PIC_PIX *p = &picBuf[y][cx * 8];
            uint8_t n[16] = { 0 }, k[8];
            for (int i = 0; i < 8; i++)
                n[k[i] = wt.map[p[i]]]++;
            int a = k[0], b = -1;
            for (int c = 1; c < 16; c++)
                if (n[c] > n[a])
                    a = c;
            for (int c = 1; c < 16; c++)
                if (c != a && n[c] > 0 && (b < 0 || n[c] > n[b]))
                    b = c;
            uint8_t bits = 0;
            if (b >= 0)
            {
                for (int i = 0; i < 8; i++)
                {
                    int c = k[i];
                    if (c == b || (c != a && webTmsDist(webTmsRgb[c][0], webTmsRgb[c][1], webTmsRgb[c][2], b) <
                                                webTmsDist(webTmsRgb[c][0], webTmsRgb[c][1], webTmsRgb[c][2], a)))
                        bits |= (uint8_t)(0x80 >> i);
                }
            }
            else
                b = a;
            unsigned o = (unsigned)(((y >> 3) * 32 + cx) * 8 + (y & 7));
            wt.want[o]            = bits;
            wt.want[WT_BYTES + o] = (uint8_t)((b << 4) | a);
        }
    }
    wt.dirty = true;
    wt.same  = 0;
}

static void webTmsVdp(uint8_t v, bool ctrl)
{
    (void)NabuPC_VDP(webCpu, false, ctrl ? NABU_IO_VDP_CTRL : NABU_IO_VDP_DATA, v);
}

// A byte that differs to the VDP: false if there is none.
static bool webTmsSend(void)
{
    if (!wt.dirty)
        return false;
    unsigned i = wt.at;
    for (int n = 0; n < 512; n++, i++)
    {
        if (i >= 2 * WT_BYTES)
            i = 0;
        if (wt.want[i] == wt.has[i])
        {
            if (++wt.same >= 2 * WT_BYTES)
            {
                wt.at    = (uint16_t)i;
                wt.dirty = false;
                return false;
            }
            continue;
        }
        wt.same = 0;
        unsigned a = i < WT_BYTES ? i : 0x2000 + i - WT_BYTES;
        if (!wt.addr || wt.next != a)
        {
            webTmsVdp((uint8_t)a, true);
            webTmsVdp((uint8_t)((a >> 8) | 0x40), true);
            wt.addr = true;
        }
        webTmsVdp(wt.want[i], false);
        wt.has[i] = wt.want[i];
        wt.next   = (uint16_t)(a + 1);
        wt.at     = (uint16_t)(i + 1);
        return true;
    }
    wt.at = (uint16_t)i;
    return true;
}

// Graphics II with the names 0-255 three times, no sprites: on VRAM that is all zeros.
static void webTmsScreen(void)
{
    static const uint8_t regs[8] = { 0x02, 0xC0, 0x06, 0xFF, 0x03, 0x36, 0x07, 0x01 };   // The backdrop black, as the status line is there.
    webTmsVdp(0x80, true);                              // Blank while the names are written.
    webTmsVdp(0x81, true);
    webTmsVdp(0x00, true);
    webTmsVdp(0x58, true);                              // 1800h: the names, three times 0-255; then no sprites.
    for (int i = 0; i < 768; i++)
        webTmsVdp((uint8_t)i, false);
    webTmsVdp(0xD0, false);
    for (int i = 0; i < 8; i++)
    {
        webTmsVdp(regs[i], true);
        webTmsVdp((uint8_t)(0x80 | i), true);
    }
}

static void webTmsStart(void)
{
    for (int c = 0; c < 256; c++)
    {
        int r = c < 216 ? c / 36 * 51 : 0, g = c < 216 ? c / 6 % 6 * 51 : 0, b = c < 216 ? c % 6 * 51 : 0, best = 1;
        for (int t = 2; t < 16; t++)
            if (webTmsDist(r, g, b, t) < webTmsDist(r, g, b, best))
                best = t;
        wt.map[c] = (uint8_t)best;
    }
    webTmsScreen();
    memset(wt.want, 0, 2 * WT_BYTES);                   // As NabuConsole_Start left the VRAM.
    memset(wt.has, 0, 2 * WT_BYTES);
    wt.at = wt.next = 0;
    wt.same  = 0;
    wt.addr  = false;
    wt.dirty = false;
    wt.y     = 0;
#ifndef NABU_HOST
    wt.base   = time_us_64();
    wt.line   = 0;
    wt.byteAt = 0;
#endif
}

// ---------------------------------------------------------------------------
// The scan lines
// ---------------------------------------------------------------------------
// Each line: what is queued goes out, in the blank.
#ifndef NABU_HOST
static struct { uint32_t n, make, makeMax, lenMax, outMax; } webMeas;   // For the log: pictures that changed (us, bytes).
#endif
static void __func_in_RAM(webOut)(t_Z80CPU *cpu)
{
#ifdef NABU_HOST
    static bool going;
    if (webDefer >= 2)
    {
        if (going || webDefer == 3 || picY == 215)
        {
            f18QSome(cpu, 56);
            going = f18QLen != 0;
        }
        return;
    }
#endif
#ifndef NABU_HOST
    uint32_t t0 = (uint32_t)time_us_64();
#endif
    bool out = picCommit(cpu);
#ifndef NABU_HOST
    t0 = (uint32_t)time_us_64() - t0;
    if (out && t0 > webMeas.outMax)
        webMeas.outMax = t0;
#else
    (void)out;
#endif
}

void __func_in_RAM(NabuWeb_Line)(t_Z80CPU *cpu)
{
    if (!webOn)
        return;
    webLines++;
    if (rnBusy())                                       // A reply: nothing else, it must not be missed.
    {
        rnPoll();
        if (rnBusy())
            return;
    }
    if (wt.on)
    {
        if (++wt.y >= 262)
            wt.y = 0;
        if (wt.y == 0)
        {
            webFrames++;
            webKeys(cpu);
            if (webLoad != L_SHOW && !rnBusy())
                webLoadStep();
            if (webDirty)
            {
                webView();
                webTmsBuild();
            }
#ifdef NABU_HOST
            NabuHost_WebFrame();
#endif
        }
#ifdef NABU_HOST
        for (int i = 0; i < WT_PER_LINE && webTmsSend(); i++)
            ;
#endif
        return;
    }
    if (!picStep(cpu))
        return;
    if (f18QLen != 0)
        webOut(cpu);
    if (picY == 0)
    {
        webFrames++;
#ifndef NABU_HOST
        if (webFrames % 600 == 0 && webMeas.n != 0)
        {
            debugf("NabuWeb: %u pictures changed, made in %u us (%u at most), up to %u bytes sent in %u us, %d palettes, %d far\r\n", (unsigned)webMeas.n,
                   (unsigned)(webMeas.make / webMeas.n), (unsigned)webMeas.makeMax, (unsigned)webMeas.lenMax, (unsigned)webMeas.outMax, picDesigns, picFar);
            memset(&webMeas, 0, sizeof(webMeas));
        }
#endif
        if (picDesigns != webDesigns && f18QLen == 0)   // New ones are on the screen.
        {
            webDesigns = picDesigns;
            webErr0    = picErr;
        }
        if (webSettle > 0 && --webSettle == 0 && (webDefer == 3 || webColours()))
        {
            picDesign = true;                           // The page's colours: a white page's tiles are shared, so its error never grows.
            picWait   = 0;
        }
        webKeys(cpu);
        if (webLoad != L_SHOW && !rnBusy())
        {
            uint64_t t0 = time_us_64();
            webLoadStep();
            if (time_us_64() - t0 > 100000)             // The frame flag is from any time since: the next is looked for.
            {
                (void)Z80CPU_readPhysicalIO(cpu, NABU_IO_VDP_CTRL);
                picPollAt = time_us_64();
                picFlagAt = picPollAt - PIC_VDP_US;
            }
        }
        if (webDirty)
            webView();
    }
    if (picY == 240)
    {
        if (picDue() && f18QLen == 0)                   // Else the one before is not out yet.
        {
#ifndef NABU_HOST
            uint32_t t0 = (uint32_t)time_us_64();
#endif
            f18QOn = true;
            picShow(cpu);
            f18QOn = false;
#ifndef NABU_HOST
            t0 = (uint32_t)time_us_64() - t0;
            if (f18QLen != 0)
            {
                webMeas.n++;
                webMeas.make += t0;
                webMeas.makeMax = t0 > webMeas.makeMax ? t0 : webMeas.makeMax;
                webMeas.lenMax  = f18QLen > webMeas.lenMax ? f18QLen : webMeas.lenMax;
            }
#endif
#ifdef NABU_HOST
            if (webDefer == 0)                          // At once, as ever: no time passes.
                f18QFlush(cpu);
#endif
        }
#ifdef NABU_HOST
        NabuHost_WebFrame();
#endif
    }
}

#ifndef NABU_HOST
void __func_in_RAM(NabuWeb_Run)(t_Z80CPU *cpu)
{
    NabuWeb_Line(cpu);
    if (rnBusy())
        return;
    if (!wt.on)
    {
        picPace();
        return;
    }
    wt.line++;                                          // 262 lines in 16.688 ms; bytes for the VDP till then.
    uint64_t now = time_us_64(), due = wt.base + (uint64_t)wt.line * 16688u / 262u;
    if (now > due + 50000)                              // Too late to catch up.
    {
        wt.base = now;
        wt.line = 0;
        due     = now;
    }
    while ((now = time_us_64()) < due)
    {
        if (now >= wt.byteAt && webTmsSend())
            wt.byteAt = now + WT_US;
    }
}
#endif

void NabuWeb_Start(t_Z80CPU *cpu, const char *path)
{
    char start[WEB_URL];
    snprintf(start, sizeof(start), "%s", path);         // Before the PSRAM it is in is used.
    const char *slash = strrchr(start, '/');
    snprintf(webDir, sizeof(webDir), "%.*s", slash != NULL ? (int)(slash - start + 1) : 0, start);
    uint8_t cols = 40, vdp = 0;
    int8_t  wide = 0;
    NabuMenu_Screen(&cols, &wide, &vdp);
    wt.on      = wide >= 0 ? wide != 1 : !NabuF18A_Present(cpu);
    wt.view    = wt.on ? 173 : 221;
    webCpu     = cpu;
    webHeap    = NWEB_MEM(cpu);
    webHeapEnd = webHeap + (size_t)NWEB_BANKS * MEMORY_PAGE_SIZE;
    if (wt.on)                                          // What the TMS9918A has and is to have: at the end, kept.
    {
        webHeapEnd -= 4 * WT_BYTES;
        wt.want = webHeapEnd;
        wt.has  = webHeapEnd + 2 * WT_BYTES;
    }
    webHeapReset();
    webLines = webFrames = webDrawn = 0;
#ifndef NABU_HOST
    webT0 = time_us_64();
#endif
    memset(&rn, 0, sizeof(rn));
    rn.mask = -1;
    memset(&wf, 0, sizeof(wf));
    webFontInit();
    webHistN   = 0;
    webSeenN   = 0;
    webPrompt  = false;
    webBarSel  = -1;
    webHeld    = 0;
    webAfter[0] = 0;
    webAdapter = false;
#ifdef WEB_WIFI
    memset(&wn, 0, sizeof(wn));
#endif
    webUrl[0]  = 0;
    webTitle[0] = 0;
    webBg      = C_WHITE;

    // A .url: its first line. A page: file:<path>.
    const char *dot = strrchr(start, '.');
    if (dot != NULL && strcasecmp(dot, ".url") == 0)
    {
        uint32_t len = 0;
        uint8_t *s = webReadCard(start, 4096, &len);
        webHome[0] = 0;
        if (s != NULL)
        {
            char *p = (char *)s;
            while (*p && isspace((unsigned char)*p))
                p++;
            if (strncasecmp(p, "[InternetShortcut]", 18) == 0)          // A Windows shortcut: its URL= line.
            {
                char *u = strstr(p, "URL=");
                p = u != NULL ? u + 4 : p;
            }
            p[strcspn(p, "\r\n")] = 0;
            snprintf(webHome, sizeof(webHome), "%s", p);
        }
    }
    else if (start[0] == 0)                                             // No file: its own page, and the menu's folder.
    {
        const char *d = NabuMenu_StartDir();
        snprintf(webHome, sizeof(webHome), "%s", WEB_HOME);
        snprintf(webDir, sizeof(webDir), "%s%s", d, d[0] != 0 ? "/" : "");
    }
    else
        snprintf(webHome, sizeof(webHome), "file:%s", start);

    for (int c = 0; c < 256; c++)
        picRgb[c] = c < 216 ? (uint16_t)(((c / 36 * 3) << 8) | ((c / 6 % 6 * 3) << 4) | (c % 6 * 3)) : 0;
    picRgbNew = true;
    if (wt.on)
        webTmsStart();
    else
    {
#ifdef NABU_HOST
        static uint8_t queue[F18_QUEUE];
        webDefer = getenv("NABU_DEFER") != NULL ? atoi(getenv("NABU_DEFER")) : 0;
#else
        static uint8_t queue[F18_QUEUE] __attribute__((section(".psram.f18q")));
#endif
        f18Q        = queue;
        picFlagHeld = false;
        picFlagAt   = picPollAt = 0;
        webErr0     = 0;
        webDesigns  = 0;
        memset(webHad, 0, sizeof(webHad));
        picTimeStart();
        picStart(cpu);
    }
    memset(picBuf, C_WHITE, sizeof(picBuf));            // After picStart, which clears it.
    for (int y = 0; y < PIC_LINES; y++)
    {
        picLine[y].on = true;
        picLine[y].v  = (int16_t)y;                     // The page's: webView.
    }
    picBorder = C_BAR;
    webPsgWrite(7, 0x7F);                               // The PSG: no tones, port A out (the mask), port B in.
    webOn      = true;
    f18Restore = !wt.on;
    webLoad    = L_SHOW;
    if (webHome[0] != 0)
        webGo(webHome, false);
    else
    {
        webMadePage(webErrPage, start, "has no URL in it");
        webLoad = L_LAYOUT;
    }
}

// The VDP again after something else had it (a plugin's menu; its VRAM cleared since): the page is sent whole.
static void __attribute__((unused)) webRedraw(t_Z80CPU *cpu)
{
    if (wt.on)
    {
        webTmsScreen();
        memset(wt.has, 0, 2 * WT_BYTES);
        wt.at = wt.next = 0;
        wt.same  = 0;
        wt.addr  = false;
        wt.dirty = true;
    }
    else
    {
        picRedraw(cpu);
        webDesigns = 0;
    }
}

void NabuWeb_Stop(t_Z80CPU *cpu)
{
    (void)cpu;
    if (webOn && rn.mask > 0)
        rnMask(0);
    webOn = false;
    wt.on = false;
}
