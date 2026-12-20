/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuText.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - A text file viewer, with any VDP
//
//                  The menu reads the file whole (1M at most) to where a cartridge goes. It is shown in text
//                  mode in the menu's font: 40 columns, or 80 on an F18A or a PICO9918 when the menu has 80.
//                  Lines are wrapped at a space if there is one, TABs are to 8 columns; LF, CR LF and CR end a
//                  line, a ^Z (CP/M) the file. UTF-8 is a character a column; anything else not ASCII is a dot.
//                  The last line of the screen says the file and the lines shown, inverted.
//
//                  Keys: up and down a line, the right arrow, YES or the space bar a screen on, the left
//                  arrow, NO or DELETE a screen back, >>> the end, <<< the start, ESC or TV/NABU the menu. A
//                  joystick is the arrows, its button a screen on (NabuConsole.c); an arrow held comes again.
//
//                  Only the bytes that change go to the VDP, a few at a time: a TMS9918A takes one every
//                  few microseconds in text mode.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifdef NAPP_PLUGIN                                     // Built into a .nap (napp/text): napp_fw.h is the firmware.
#include "napp_fw.h"
#include "drivers/NABU/NabuText.h"
#else
#include "Z80CPU.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdint.h>
#include <pico/stdlib.h>

#include "drivers/NABU/NabuPC.h"
#include "drivers/NABU/NabuConsole.h"
#include "drivers/NABU/NabuMenu.h"
#include "drivers/NABU/NabuText.h"
#endif

#define TXT_ROWS        24
#define TXT_VIEW        (TXT_ROWS - 1)                  // Lines of the file; then the status line.
#define TXT_MAXW        80
#define TXT_BACK        65536                           // How far back a line is looked for (a line with no end).
#define TXT_US_TMS      4                               // Between bytes to a TMS9918A in text mode.
#define TXT_SLICE_US    500                             // Then the keyboard is looked at.
#define TXT_PER_LINE    8                               // In the DLL: bytes a scan line.

#ifdef NABU_HOST
#define TXT_PSRAM
#else
#define TXT_PSRAM       __attribute__((section(".psram.text")))     // Not in SRAM, which is full.
#endif

static uint8_t     txtWant[TXT_ROWS * TXT_MAXW] TXT_PSRAM, txtHas[TXT_ROWS * TXT_MAXW] TXT_PSRAM;
static char        txtName[64] TXT_PSRAM;
static const uint8_t *txtBuf;
static uint32_t    txtSize, txtTop, txtTopLine, txtLines, txtEndTop;
static int         txtW;
static bool        txtOn, txtUtf8, txtTms, txtDirty, txtAddr, txtLeaving;
static uint16_t    txtAt, txtNext, txtSame;
static t_Z80CPU   *txtCpu;
#ifndef NABU_HOST
static uint64_t    txtByteAt;
#endif

bool NabuText_IsText(const char *name)
{
    static const char *const ext[] = { ".txt", ".asc", ".nfo", ".diz", ".me", ".md", ".log", ".1st", ".doc" };
    const char *dot = strrchr(name, '.');
    if (dot == NULL || strchr(dot, '/') != NULL)
        return false;
    for (unsigned i = 0; i < sizeof(ext) / sizeof(ext[0]); i++)
        if (strcasecmp(dot, ext[i]) == 0)
            return true;
    return false;
}

// ---------------------------------------------------------------------------
// Lines
// ---------------------------------------------------------------------------
static bool txtEnds(uint8_t c)
{
    return c == '\n' || c == '\r' || c == '\f';
}

// The screen's line from off: its text into out (txtW columns, spaces after it) if out is not NULL, and where the
// next one starts.
static uint32_t txtLine(uint32_t off, uint8_t *out)
{
    uint32_t i = off, brk = 0;
    int      col = 0, brkCol = 0;
    while (i < txtSize)
    {
        uint8_t c = txtBuf[i];
        if (c == '\n' || c == '\f')
        {
            i++;
            break;
        }
        if (c == '\r')
        {
            i++;
            if (i < txtSize && txtBuf[i] == '\n')
                i++;
            break;
        }
        int w = c == '\t' ? 8 - col % 8 : c == 0 || (txtUtf8 && c >= 0x80 && c < 0xC0) ? 0 : 1;
        if (col + w > txtW)                             // Wrapped: after the last space, if there was one.
        {
            if (c == ' ' || c == '\t')
                i++;
            else if (brk > off)
            {
                i   = brk;
                col = brkCol;
            }
            break;
        }
        if (out != NULL)
        {
            if (c == '\t')
                memset(out + col, ' ', (size_t)w);
            else if (w == 1)
                out[col] = c >= 0x20 && c < 0x7F ? c : '.';
        }
        col += w;
        i++;
        if (c == ' ' || c == '\t')
        {
            brk    = i;
            brkCol = col;
        }
    }
    if (out != NULL)
        memset(out + col, ' ', (size_t)(txtW - col));
    return i;
}

// Where the screen's line before the one at off starts.
static uint32_t txtPrev(uint32_t off)
{
    if (off == 0)
        return 0;
    uint32_t s = off;
    if (txtBuf[s - 1] == '\n')                          // Back over the end of the line before.
    {
        s--;
        if (s > 0 && txtBuf[s - 1] == '\r')
            s--;
    }
    else if (txtEnds(txtBuf[s - 1]))
        s--;
    uint32_t limit = s > TXT_BACK ? s - TXT_BACK : 0;
    while (s > limit && !txtEnds(txtBuf[s - 1]))        // To where that line starts,
        s--;
    for (;;)                                            // then on as it is wrapped.
    {
        uint32_t n = txtLine(s, NULL);
        if (n >= off || n == s)
            return s;
        s = n;
    }
}

// ---------------------------------------------------------------------------
// The screen
// ---------------------------------------------------------------------------
static void txtDraw(void)
{
    uint32_t at = txtTop;
    for (int r = 0; r < TXT_VIEW; r++)
    {
        uint8_t *row = txtWant + r * txtW;
        if (at < txtSize)
            at = txtLine(at, row);
        else
            memset(row, ' ', (size_t)txtW);
    }
    if (txtSize == 0)
        memcpy(txtWant + txtW + 1, "(The file is empty)", 19);

    char right[40], line[TXT_MAXW + 1];
    uint32_t last = txtTopLine + TXT_VIEW < txtLines ? txtTopLine + TXT_VIEW : txtLines;
    snprintf(right, sizeof(right), "%lu-%lu/%lu ", (unsigned long)(txtLines ? txtTopLine + 1 : 0), (unsigned long)last, (unsigned long)txtLines);
    int rl = (int)strlen(right), room = txtW - rl - 2;
    snprintf(line, sizeof(line), " %-*.*s %s", room, room, txtName, right);
    uint8_t *bar = txtWant + TXT_VIEW * txtW;
    for (int c = 0; c < txtW; c++)
        bar[c] = (uint8_t)((line[c] >= 0x20 && line[c] < 0x7F ? line[c] : ' ') | 0x80);    // The inverted font.
    txtDirty = true;
    txtSame  = 0;
}

static void txtVdp(uint8_t v, bool ctrl)
{
    (void)NabuPC_VDP(txtCpu, false, ctrl ? NABU_IO_VDP_CTRL : NABU_IO_VDP_DATA, v);
}

static void txtVdpAt(uint16_t a)
{
    txtVdp((uint8_t)a, true);
    txtVdp((uint8_t)(0x40 | (a >> 8)), true);
}

// A byte that differs to the VDP: false if there is none.
static bool txtSend(void)
{
    if (!txtDirty)
        return false;
    unsigned n = (unsigned)(TXT_ROWS * txtW), i = txtAt;
    for (unsigned k = 0; k < n; k++, i++)
    {
        if (i >= n)
            i = 0;
        if (txtWant[i] == txtHas[i])
        {
            if (++txtSame >= n)
            {
                txtDirty = false;
                txtAt    = (uint16_t)i;
                return false;
            }
            continue;
        }
        txtSame = 0;
        uint16_t a = (uint16_t)((txtW == 80 ? 0x1000 : 0x1800) + i);
        if (!txtAddr || txtNext != a)
        {
            txtVdpAt(a);
            txtAddr = true;
        }
        txtVdp(txtWant[i], false);
        txtHas[i] = txtWant[i];
        txtNext   = (uint16_t)(a + 1);
        txtAt     = (uint16_t)(i + 1);
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Keys
// ---------------------------------------------------------------------------
static void txtDown(int n)
{
    while (n-- > 0 && txtTop < txtEndTop)
    {
        txtTop = txtLine(txtTop, NULL);
        txtTopLine++;
    }
}

static void txtUp(int n)
{
    while (n-- > 0 && txtTop > 0)
    {
        txtTop = txtPrev(txtTop);
        if (txtTopLine > 0)
            txtTopLine--;
    }
}

static void txtScreen(void);

static void txtKeys(void)
{
    int b;
    while ((b = NabuConsole_Key()) >= 0)
    {
        uint32_t was = txtTop;
        switch (b)
        {
            case 0xE3: case '\r': txtDown(1); break;                    // Down, GO
            case 0xE2:            txtUp(1); break;                      // Up
            case 0xE0: case 0xE7: case ' ': txtDown(TXT_VIEW - 1); break;   // Right, YES
            case 0xE1: case 0xE6: case 0x7F: case 8: txtUp(TXT_VIEW - 1); break;   // Left, NO
            case 0xE4:                                                  // >>>: the end.
                txtTop     = txtEndTop;
                txtTopLine = txtLines > TXT_VIEW ? txtLines - TXT_VIEW : 0;
                break;
            case 0xE5:                                                  // <<<: the start.
                txtTop     = 0;
                txtTopLine = 0;
                break;
            case 0x1B: case 0xEA:                                       // ESC, TV/NABU
                if (!txtLeaving)
                {
                    txtLeaving = true;
                    debugf("NabuText: back to the menu\r\n");
                    NabuMenu_Return(txtCpu);
                }
                return;
            default:
                break;
        }
        if (txtTop != was)
            txtDraw();
    }
}

// ---------------------------------------------------------------------------
// Running
// ---------------------------------------------------------------------------
void NabuText_Line(t_Z80CPU *cpu)
{
    if (!txtOn || cpu != txtCpu)
        return;
    txtKeys();
#ifdef NABU_HOST
    for (int i = 0; i < TXT_PER_LINE && txtSend(); i++)
        ;
#endif
}

#ifndef NABU_HOST
void NabuText_Run(t_Z80CPU *cpu)
{
    NabuText_Line(cpu);
    if (!txtOn)
        return;
    uint64_t t0 = time_us_64(), now;
    while ((now = time_us_64()) - t0 < TXT_SLICE_US && txtDirty)
    {
        if (now >= txtByteAt && txtSend())
            txtByteAt = now + (txtTms ? TXT_US_TMS : 1);
    }
}
#endif

// ---------------------------------------------------------------------------
// Start and stop
// ---------------------------------------------------------------------------
static bool txtIsUtf8(void)
{
    uint32_t n = txtSize < 65536 ? txtSize : 65536;
    bool     any = false;
    for (uint32_t i = 0; i < n; i++)
    {
        uint8_t c = txtBuf[i];
        if (c < 0x80)
            continue;
        int more = (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : -1;
        if (more < 0)
            return false;
        for (int k = 1; k <= more; k++)
            if (i + k < n && (txtBuf[i + k] & 0xC0) != 0x80)
                return false;
        i  += (uint32_t)more;
        any = true;
    }
    return any;
}

void NabuText_Start(t_Z80CPU *cpu, const uint8_t *text, uint32_t size, const char *path)
{
    uint8_t cols = 40, vdp = 0;
    int8_t  wide = 0;
    NabuMenu_Screen(&cols, &wide, &vdp);
    txtCpu  = cpu;
    txtBuf  = text;
    txtSize = size;
    for (uint32_t i = 0; i < size; i++)                 // A ^Z: CP/M's end of the file.
        if (text[i] == 0x1A)
        {
            txtSize = i;
            break;
        }
    txtW    = cols == 80 && wide == 1 ? 80 : 40;
    txtTms  = txtW != 80;                               // 40 columns may be a TMS9918A.
    txtUtf8 = txtIsUtf8();
    const char *base = strrchr(path, '/');
    snprintf(txtName, sizeof(txtName), "%s", base != NULL ? base + 1 : path);

    txtLines = 0;
    for (uint32_t at = 0; at < txtSize; txtLines++)
        at = txtLine(at, NULL);
    txtEndTop = txtSize;
    for (int i = 0; i < TXT_VIEW && txtEndTop > 0; i++)
        txtEndTop = txtPrev(txtEndTop);
    txtTop = txtTopLine = 0;

    txtScreen();
    txtLeaving = false;
#ifndef NABU_HOST
    txtByteAt = 0;
#endif
    txtOn = true;
    txtDraw();
    debugf("NabuText: %s, %lu bytes, %lu lines, %d columns%s\r\n", txtName, (unsigned long)txtSize, (unsigned long)txtLines, txtW, txtUtf8 ? ", UTF-8" : "");
}

// Text mode as the menu's: the glyphs at 0800h, the names at 1800h (1000h in 80 columns). The F18A's colour of each
// position (the menu's) white on black. Nothing shown yet (txtDraw).
static void txtScreen(void)
{
    const uint8_t regs[8] = { (uint8_t)(txtW == 80 ? 0x04 : 0x00), 0x90, (uint8_t)(txtW == 80 ? 0x04 : 0x06), 0x80, 0x01, 0x76, 0x00, 0xF1 };
    for (int r = 0; r < 8; r++)
    {
        txtVdp(regs[r], true);
        txtVdp((uint8_t)(0x80 | r), true);
    }
    txtVdpAt(0x0800);
    for (int i = 0; i < 2048; i++)
        txtVdp(NabuMenu_Font()[i], false);
    txtVdpAt(0x2000);
    for (int i = 0; i < TXT_ROWS * 80; i++)
        txtVdp(0xF1, false);
    uint16_t names = txtW == 80 ? 0x1000 : 0x1800;
    txtVdpAt(names);
    for (int i = 0; i < TXT_ROWS * txtW; i++)
        txtVdp(' ', false);
    txtVdpAt(0x3FFE);                                   // 'M' and the columns, for the tests (mame/test.py).
    txtVdp('M', false);
    txtVdp((uint8_t)txtW, false);
    txtVdp(0xD0, true);                                 // The display on.
    txtVdp(0x81, true);
    memset(txtHas, ' ', sizeof(txtHas));
    txtAt = txtNext = txtSame = 0;
    txtAddr = false;
}

// The VDP again after something else had it (a plugin's menu): the screen set up and the text sent again.
static void __attribute__((unused)) txtRedraw(t_Z80CPU *cpu)
{
    (void)cpu;
    txtScreen();
    txtDraw();
}

void NabuText_Stop(t_Z80CPU *cpu)
{
    (void)cpu;
    txtOn = false;
}
