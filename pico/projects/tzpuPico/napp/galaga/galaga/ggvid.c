// SPDX-License-Identifier: BSD-3-Clause
// ggvid.c -- Galaga's picture (ggvid.h).
//
// Ported from MAME 0.288's galaga_v.cpp and galaga.cpp's palette, layouts
// and init_galaga (Nicola Salmoria) and starfield_05xx.cpp (Robert
// Hildinger), BSD-3-Clause, by the Parrot Cart contributors. The graphics come from
// the user's own ROMs at run time.
#include "ggvid.h"

#include <string.h>

#include "resnet/resnet.h"

#ifndef GGVID_HOT
#if defined(__arm__)
#define GGVID_HOT __attribute__((section(".time_critical.ggvid")))   // (in RAM either way: porting.md)
#else
#define GGVID_HOT
#endif
#endif

uint32_t ggvid_rgb[GGVID_PENS];

// pens for each colour's four pixel values; 0xff where it's clear
static uint8_t chr_pen[64][4], spr_pen[64][4];
static uint8_t chr_clear0[64];          // pixel value 0 is clear in this colour
static uint8_t chr_blank[256];          // the character has only pixel value 0
// the graphics turned as the screen shows them: a line of 8 (characters)
// or 16 (sprites) pixels, 2 bits each, the leftmost in the low bits
static uint16_t crow[256][8];
static uint32_t srow[128][16];
static uint8_t rev4[256];               // a byte's four 2-bit pixels reversed

// the graphics as the ROMs hold them (MAME's charlayout_2bpp and spritelayout_galaga)
static inline int px2(uint8_t b, int xb) { return ((b >> (7 - xb)) & 1) << 1 | ((b >> (3 - xb)) & 1); }
static inline int chr_px(int code, int x, int y) {
    const uint8_t *g = gg_rom.gfx1 + code * 16;
    return x < 4 ? px2(g[8 + y], x) : px2(g[y], x - 4);
}
static inline int spr_px(int code, int x, int y) {
    const uint8_t *g = gg_rom.gfx2 + code * 64;
    return px2(g[(x >> 2) * 8 + (y & 7) + (y >> 3) * 32], x & 3);
}

void ggvid_init(void) {
    const uint8_t *prom = gg_rom.proms;
    static const int resistances[3] = {1000, 470, 220};
    double rw[3], gw[3], bw[2];
    compute_resistor_weights(0, 255, -1.0, 3, &resistances[0], rw, 0, 0, 3, &resistances[0], gw, 0, 0, 2, &resistances[1], bw,
                             0, 0);
    uint32_t ind[96];
    for (int i = 0; i < 32; i++) {
        const uint8_t c = prom[i];
        const int r = combine_weights(rw, (c >> 0) & 1, (c >> 1) & 1, (c >> 2) & 1);
        const int g = combine_weights(gw, (c >> 3) & 1, (c >> 4) & 1, (c >> 5) & 1);
        const int b = combine_weights(bw, (c >> 6) & 1, (c >> 7) & 1);
        ind[i] = (uint32_t)(r << 16 | g << 8 | b);
    }
    double rs[2], gs[2], bs[2];
    compute_resistor_weights(0, 255, -1.0, 2, &resistances[1], rs, resistances[0], 0, 2, &resistances[1], gs, resistances[0], 0, 2,
                             &resistances[1], bs, 0, 0);
    for (int i = 0; i < 64; i++) {
        const int r = combine_weights(rs, (i >> 0) & 1, (i >> 1) & 1);
        const int g = combine_weights(gs, (i >> 2) & 1, (i >> 3) & 1);
        const int b = combine_weights(bs, (i >> 4) & 1, (i >> 5) & 1);
        ind[32 + i] = (uint32_t)(r << 16 | g << 8 | b);
    }
    ggvid_rgb[0] = 0;
    for (int i = 0; i < 96; i++) ggvid_rgb[1 + i] = ind[i];
    for (int c = 0; c < 64; c++)
        for (int p = 0; p < 4; p++) {
            const int ci = (prom[0x20 + c * 4 + p] & 0x0f) | 0x10;
            chr_pen[c][p] = ci == 0x1f ? 0xff : (uint8_t)(1 + ci);
            const int si = prom[0x120 + c * 4 + p] & 0x0f;
            spr_pen[c][p] = si == 0x0f ? 0xff : (uint8_t)(1 + si);
        }
    for (int c = 0; c < 64; c++) chr_clear0[c] = chr_pen[c][0] == 0xff;
    // turned: a landscape pixel (x, y) of an n-pixel cell is the screen's (n-1-y, x)
    for (int code = 0; code < 256; code++) {
        int any = 0;
        for (int v = 0; v < 8; v++) {
            uint16_t row = 0;
            for (int u = 0; u < 8; u++) {
                const int px = chr_px(code, v, 7 - u);
                any |= px;
                row |= (uint16_t)(px << (2 * u));
            }
            crow[code][v] = row;
        }
        chr_blank[code] = !any;
    }
    for (int code = 0; code < 128; code++)
        for (int v = 0; v < 16; v++) {
            uint32_t row = 0;
            for (int u = 0; u < 16; u++) row |= (uint32_t)spr_px(code, v, 15 - u) << (2 * u);
            srow[code][v] = row;
        }
    for (int b = 0; b < 256; b++)
        rev4[b] = (uint8_t)(((b & 3) << 6) | ((b >> 2 & 3) << 4) | ((b >> 4 & 3) << 2) | (b >> 6 & 3));
}

// tilemap_scan: the tilemap's (col, row), 36 x 28 on the landscape bitmap, to video RAM
static inline int tile_index(int col, int row) {
    row += 2;
    col -= 2;
    return (col & 0x20) ? row + ((col & 0x1f) << 5) : col + (row << 5);
}

// ---- MAME's bitmap, for the tests --------------------------------------------------------
void ggvid_landscape(const gg_pic_t *p, uint8_t *pens) {
    memset(pens, 0, 288 * 224);
    if (p->star_on)
        for (int i = 0; i < gg_nstars; i++) {
            const gg_star_t *s = &gg_stars[i];
            const uint32_t k = ((uint32_t)s->at + 65535u - p->star_p0) % 65535u;
            if (k >= 224u * 256u) continue;
            if (s->set != p->star_a && s->set != p->star_b) continue;
            pens[(k >> 8) * 288 + 16 + (k & 255)] = (uint8_t)(1 + 32 + s->colour);
        }
    static const int gfx_offs[2][2] = {{0, 1}, {2, 3}};
    for (int offs = 0; offs < 0x80; offs += 2) {
        const int sprite = p->spr[0][offs] & 0x7f, colour = p->spr[0][offs + 1] & 0x3f;
        const int sx = p->spr[1][offs + 1] - 40 + 0x100 * (p->spr[2][offs + 1] & 3);
        int sy = 256 - p->spr[1][offs] + 1;
        int flipx = p->spr[2][offs] & 1, flipy = (p->spr[2][offs] & 2) >> 1;
        const int sizex = (p->spr[2][offs] & 4) >> 2, sizey = (p->spr[2][offs] & 8) >> 3;
        sy -= 16 * sizey;
        sy = (sy & 0xff) - 32;
        if (p->flip) {
            flipx ^= 1;
            flipy ^= 1;
        }
        for (int y = 0; y <= sizey; y++)
            for (int x = 0; x <= sizex; x++) {
                const int code = (sprite + gfx_offs[y ^ (sizey * flipy)][x ^ (sizex * flipx)]) & 0x7f;
                for (int py = 0; py < 16; py++)
                    for (int px = 0; px < 16; px++) {
                        const int dx = sx + 16 * x + (flipx ? 15 - px : px), dy = sy + 16 * y + (flipy ? 15 - py : py);
                        if (dx < 0 || dx >= 288 || dy < 0 || dy >= 224) continue;
                        const uint8_t pen = spr_pen[colour][spr_px(code, px, py)];
                        if (pen != 0xff) pens[dy * 288 + dx] = pen;
                    }
            }
    }
    // the tilemap: flipped, the whole layer turns (the tiles from the
    // mirrored set, code | 0x80, drawn upside down)
    for (int col = 0; col < 36; col++)
        for (int row = 0; row < 28; row++) {
            const int i = p->flip ? tile_index(35 - col, 27 - row) : tile_index(col, row);
            const int code = (p->vram[i] & 0x7f) | (p->flip ? 0x80 : 0), colour = p->vram[i + 0x400] & 0x3f;
            for (int y = 0; y < 8; y++)
                for (int x = 0; x < 8; x++) {
                    const uint8_t pen = chr_pen[colour][chr_px(code, x, p->flip ? 7 - y : y)];
                    if (pen != 0xff) pens[(row * 8 + y) * 288 + col * 8 + x] = pen;
                }
        }
}

// ---- the turned play area, a chunk at a time ---------------------------------------------
// out is 224 x 32; line l of chunk c is the play area's line 32c + l, the
// landscape bitmap's column 16 + 32c + l
static inline GGVID_HOT void put_row16(uint8_t *line, int x0, uint32_t row, const uint8_t *pen) {
    // 16 pixels at x0 (may be off either side)
    if (!row) return;
    for (int u = 0; u < 16; u++, row >>= 2) {
        const int x = x0 + u;
        const uint8_t q = pen[row & 3];
        if (q != 0xff && (unsigned)x < GGVID_PLAY_W) line[x] = q;
    }
}

GGVID_HOT void ggvid_chunk(const gg_pic_t *p, int c, uint8_t *out) {
    memset(out, 0, GGVID_PLAY_W * GGVID_CHUNK);
    const int y0 = 16 + c * GGVID_CHUNK;            // the landscape column of the chunk's first line
    // the stars
    if (p->star_on)
        for (int i = 0; i < gg_nstars; i++) {
            const gg_star_t *s = &gg_stars[i];
            uint32_t k = (uint32_t)s->at + 65535u - p->star_p0;
            if (k >= 65535u) k -= 65535u;
            if (k >= 224u * 256u || ((k & 255) >> 5) != (uint32_t)c) continue;
            if (s->set != p->star_a && s->set != p->star_b) continue;
            out[(k & 31) * GGVID_PLAY_W + 223 - (k >> 8)] = (uint8_t)(1 + 32 + s->colour);
        }
    // the sprites, in MAME's order
    static const uint8_t gfx_offs[2][2] = {{0, 1}, {2, 3}};
    for (int offs = 0; offs < 0x80; offs += 2) {
        const uint8_t a3 = p->spr[2][offs];
        const int sizex = (a3 & 4) >> 2, sizey = (a3 & 8) >> 3;
        const int sx = p->spr[1][offs + 1] - 40 + 0x100 * (p->spr[2][offs + 1] & 3);
        if (sx + 16 * (sizex + 1) <= y0 || sx >= y0 + GGVID_CHUNK) continue;
        int sy = 256 - p->spr[1][offs] + 1;
        sy -= 16 * sizey;
        sy = (sy & 0xff) - 32;
        const int sprite = p->spr[0][offs] & 0x7f, colour = p->spr[0][offs + 1] & 0x3f;
        const int flipx = (a3 & 1) ^ p->flip, flipy = ((a3 & 2) >> 1) ^ p->flip;
        const uint8_t *pen = spr_pen[colour];
        for (int y = 0; y <= sizey; y++)
            for (int x = 0; x <= sizex; x++) {
                const int code = (sprite + gfx_offs[y ^ (sizey * flipy)][x ^ (sizex * flipx)]) & 0x7f;
                const int lx = sx + 16 * x, ly = sy + 16 * y;   // the cell's landscape corner
                const int u0 = 223 - (ly + 15);                 // its left on the turned screen
                for (int v = 0; v < 16; v++) {
                    const int line = lx + v - y0;
                    if ((unsigned)line >= GGVID_CHUNK) continue;
                    uint32_t row = srow[code][flipx ? 15 - v : v];
                    if (flipy)
                        row = (uint32_t)rev4[row & 255] << 24 | (uint32_t)rev4[row >> 8 & 255] << 16 |
                              (uint32_t)rev4[row >> 16 & 255] << 8 | rev4[row >> 24];
                    put_row16(out + line * GGVID_PLAY_W, u0, row, pen);
                }
            }
    }
    // the characters: landscape columns 2 + 4c to 5 + 4c
    for (int k = 0; k < 4; k++) {
        const int col = 2 + 4 * c + k;
        uint8_t *base = out + k * 8 * GGVID_PLAY_W;
        for (int row = 0; row < 28; row++) {
            const int i = p->flip ? tile_index(35 - col, 27 - row) : tile_index(col, row);
            const int code = (p->vram[i] & 0x7f) | (p->flip ? 0x80 : 0), colour = p->vram[i + 0x400] & 0x3f;
            if (chr_blank[code] && chr_clear0[colour]) continue;
            const uint8_t *pen = chr_pen[colour];
            const int u0 = (27 - row) * 8;
            for (int v = 0; v < 8; v++) {
                uint16_t r = crow[code][v];
                if (p->flip) r = (uint16_t)(rev4[r & 255] << 8 | rev4[r >> 8]);
                uint8_t *d = base + v * GGVID_PLAY_W + u0;
                for (int u = 0; u < 8; u++, r >>= 2) {
                    const uint8_t q = pen[r & 3];
                    if (q != 0xff) d[u] = q;
                }
            }
        }
    }
}

uint16_t ggvid_hud_cell(const gg_pic_t *p, int r, int col) {
    const int i = tile_index(r, 27 - col);      // the turned screen's row r is the landscape column r
    return (uint16_t)((p->vram[i] & 0x7f) | (p->vram[i + 0x400] & 0x3f) << 8);
}

void ggvid_char(int code, int colour, uint8_t *out) {
    const uint8_t *pen = chr_pen[colour & 0x3f];
    for (int v = 0; v < 8; v++) {
        uint16_t r = crow[code & 0xff][v];
        for (int u = 0; u < 8; u++, r >>= 2) {
            const uint8_t q = pen[r & 3];
            out[v * 8 + u] = q == 0xff ? 0 : q;
        }
    }
}
