// handy.h -- the Atari Lynx as one C machine, from Handy by K. Wilkins
// (zlib, LICENSE here). Altered for Parrot Cart: see VENDORED.md.
//
//   lynx_load(image, size, bios, cartmem, cartmem_size)   once, then lynx_reset()
//   each TV frame:  lynx_set_buttons(b); lynx_run(ticks)   (16 MHz ticks)
//   after a run:    lynx_frames() counts finished pictures; lynx_picture()
//                   and lynx_palette() give the last one.
//
//
// Copyright (c) 2004 K. Wilkins
//
// This software is provided 'as-is', without any express or implied warranty.
// In no event will the authors be held liable for any damages arising from
// the use of this software.
//
// Permission is granted to anyone to use this software for any purpose,
// including commercial applications, and to alter it and redistribute it
// freely, subject to the following restrictions:
//
// 1. The origin of this software must not be misrepresented; you must not
//    claim that you wrote the original software. If you use this software
//    in a product, an acknowledgment in the product documentation would be
//    appreciated but is not required.
//
// 2. Altered source versions must be plainly marked as such, and must not
//    be misrepresented as being the original software.
//
// 3. This notice may not be removed or altered from any source distribution.
//
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define LYNX_TICKS_PER_SECOND 16000000u

// lynx_set_buttons()' bits (Handy's)
#define LYNX_A      0x0001
#define LYNX_B      0x0002
#define LYNX_OPT2   0x0004
#define LYNX_OPT1   0x0008
#define LYNX_LEFT   0x0010
#define LYNX_RIGHT  0x0020
#define LYNX_UP     0x0040
#define LYNX_DOWN   0x0080
#define LYNX_PAUSE  0x0100

#define LYNX_W 160
#define LYNX_H 102

// The cart image as it is on the card: a .lnx (with its 64-byte header) or
// a headerless dump (.lyx; many .lnx are these too). bios: the 512 bytes of
// lynxboot.img. cartmem: room for the cart's banks, read and written as the
// game runs (in the PSRAM on the cart): bank 0, bank 1 and the AUDIN banks,
// up to 4 x 512 KB; give at least lynx_cart_room(image, size). image may
// point into cartmem past that room. Returns 0, or a negative error:
// -1 no room, -2 a bank size the Lynx doesn't have, -3 the BIOS isn't
// lynxboot.img (its CRC32 isn't 0x0D973C9D).
uint32_t lynx_cart_room(const uint8_t *image, uint32_t size);
int lynx_load(const uint8_t *image, uint32_t size, const uint8_t *bios, uint8_t *cartmem, uint32_t cartmem_size);
void lynx_reset(void);
void lynx_set_buttons(uint32_t buttons);
// runs the machine for at least ticks of its 16 MHz clock
void lynx_run(uint32_t ticks);
// the cart's name and rotation from its header ("" and 0 without one;
// 1 left, 2 right)
const char *lynx_cart_name(void);
int lynx_cart_rotation(void);

// ---- the picture ---------------------------------------------------------------
// finished pictures so far
uint32_t lynx_frames(void);
// lynx_picture_mark(): remember the last picture; lynx_picture_same(): every
// picture finished since (lines and colours) was the same as the one before
// it, so the last is still that one (false after a reset)
void lynx_picture_mark(void);
bool lynx_picture_same(void);
// the last finished picture: 102 lines of 80 bytes, two pixels a byte, the
// left one in the high nibble, as the LCD showed it (a flipped screen
// already turned the right way)
const uint8_t *lynx_picture(void);
// its colours, 16 for each of its 102 lines as the line DMA saw them (a
// game can change them between lines): 0x0RGB, 4 bits each
const uint16_t (*lynx_palette(void))[16];
// its lines with a write to the palette between them and the line above, as
// bits (bit y of word y / 32 for line y): a line without has the palette of
// the line above. NULL if not known (not all 102 lines drawn in order).
const uint32_t *lynx_palette_new(void);

// ---- the sound -----------------------------------------------------------------
// Each of the four channels as it is now, for a sound chip that isn't the
// Lynx's to play: how often its waveform repeats and how loud it is.
typedef struct {
    uint32_t hz_x16;    // the waveform's frequency in 1/16 Hz (0: not running)
    uint8_t level;      // 0-127, its swing, after the attenuation
    bool noise;         // the LFSR's taps make noise, not a tone
    int8_t out;         // the DAC's value now
} lynx_voice_t;
void lynx_sound(lynx_voice_t v[4]);
// The Lynx's clock (16 MHz ticks) since lynx_reset(), without wrapping
uint64_t lynx_clock(void);
// Samples a game writes to the channels' outputs itself (AUDxOUTVAL), as
// Handy's mixer hears them. With lynx_dac_on(true), Handy calls the
// plugin's lynx_dac() with the four outputs, each with its stereo
// attenuation, left and right added (-1024 to 1016), at the clock of each
// write that changes it. lynx_dac() must not call anything here (lynx_*).
void lynx_dac_on(bool on);
void lynx_dac(uint64_t clock, int level);

// ---- counters, for the plugin's note and the benches ---------------------------
typedef struct {
    uint32_t instructions;   // 65C02 instructions run
    uint32_t sprites;        // Suzy's sprites drawn
    uint32_t pixels;         // Suzy's pixels written
    uint32_t mikey_updates;  // timer events
} lynx_counts_t;
extern lynx_counts_t lynx_counts;
