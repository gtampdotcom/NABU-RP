// SPDX-License-Identifier: BSD-3-Clause
// ggvid.h -- Galaga's picture from the board's state at a VBLANK (gg.h):
// MAME 0.288's galaga_v.cpp (the palette, the tilemap, the sprites) and
// starfield_05xx.cpp, drawn in pens.
//
// A pen is 1 + MAME's indirect colour (0-15 the sprites', 16-31 the
// characters', 32-95 the stars'), and 0 is the black the screen is filled
// with first. ggvid_rgb[] has their colours.
//
//   ggvid_landscape  the whole 288 x 224 bitmap as MAME draws it (the Mac's tests)
//   ggvid_chunk      32 lines of the play area as the screen shows it: the
//                    game's monitor is turned (ROT90), so the play area is
//                    224 wide and 256 high; chunk c is its lines 32c to 32c+31
#pragma once
#include <stdint.h>

#include "gg.h"

#define GGVID_PENS 97
#define GGVID_PLAY_W 224                // the play area, turned as the monitor is
#define GGVID_PLAY_H 256
#define GGVID_CHUNK 32                  // lines a chunk

extern uint32_t ggvid_rgb[GGVID_PENS];  // 0xRRGGBB

// the palette and graphics from gg_rom (after gg_init)
void ggvid_init(void);
// MAME's bitmap: 288 x 224 pens, as screen_update_galaga draws it
void ggvid_landscape(const gg_pic_t *p, uint8_t *pens);
// 224 x 32 pens: lines 32c to 32c+31 of the turned play area (out: 224 a line)
void ggvid_chunk(const gg_pic_t *p, int c, uint8_t *out);

// the status rows: the characters at the top (rows 0 and 1) and the
// bottom (rows 34 and 35) of the turned screen, 28 a row, as tile code
// (bits 0-6) and colour (bits 8-13); cell col of row r
uint16_t ggvid_hud_cell(const gg_pic_t *p, int r, int col);
// a character's 8 lines as the turned screen shows them, as pens: 8 x 8
// (out: 8 a line); 0 where it's clear
void ggvid_char(int code, int colour, uint8_t *out);
