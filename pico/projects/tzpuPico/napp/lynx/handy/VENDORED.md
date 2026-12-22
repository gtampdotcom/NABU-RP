# Handy, as the plugin has it

The Atari Lynx here is Handy by K. Wilkins, under the zlib license
(`LICENSE`), from [libretro-handy](https://github.com/libretro/libretro-handy)
at bc55d46 (2026-04-20), its `lynx/` folder. It is altered, as the license
asks to be said: Handy's C++ classes are one machine in C, and the parts the
cart has no use for are gone.

## The files

| File | From | How |
|---|---|---|
| `LICENSE` | `lynx/license.txt` | as it is |
| `lynxdef.h` | `lynx/lynxdef.h` | as it is |
| `c6502mak.h` | `lynx/c6502mak.h` | `PS()` and `PS(x)` are `cpu_ps_get()` and `cpu_ps_set(x)`; `WAI` and `STP` end a run of instructions (`CPU_RUN_END()`) |
| `cpu_ops.inc` | the opcode `switch` of `lynx/c65c02.h` | a table of labels instead of the `switch` (below); `RTI` ends a run of instructions |
| `handy_types.h` | the types and constants of `lynx/susie.h` and `lynx/mikie.h` | without the classes |
| `susie.inc` | `lynx/susie.cpp` | below |
| `mikie.inc` | `lynx/mikie.cpp` | below |
| `handy.c` | `lynx/system.cpp`, `cart.cpp`, `memmap.cpp`, `rom.cpp`, `ram.cpp` and `c65c02.h` | written again in C, below |
| `handy.h` | | new: the plugin's calls |

## What changed

- **One machine.** Each class's members are file-scope statics, and its
  methods are functions named for the part (`susie_PaintSprites`,
  `mikie_Update`, `cart_Peek0`). `handy.c` includes the rest, so the
  compiler sees it all at once.
- **Memory.** Handy's table of a handler for each of the 65,536 addresses
  is gone. RAM below `$FC00` is read and written directly, and
  `$FC00-$FFFF` goes to Suzy, Mikey, the boot ROM or RAM by the memory map
  register at `$FFF9`, as `memmap.cpp` sets it.
- **The CPU.** `CSystem::Update` and `C65C02::Update` are one loop,
  `cpu_exec()`. While it runs, the registers, the clock, Mikey's next event,
  the IRQ line and the sleep flag are its locals, so the compiler keeps them
  in registers. They go back to the globals before anything outside the CPU
  runs (a read or write at `$FC00` and up, Mikey's update) and come back
  after. After Handy's checks (the run's end, Mikey's next event, an IRQ,
  sleep) it runs instructions back to back until the clock reaches the
  nearer of the run's end and Mikey's next event; a read or write outside
  RAM, Mikey's update, `WAI`, `STP` and `RTI` end that, and the checks come
  again. Each opcode is reached through a table of the cases' addresses
  (GCC's labels as values: `op_XX`, and `goto op_end` for `break`).
- **The cart.** The banks are in memory the plugin gives (the PSRAM).
  Handy's CRC list of carts without a header isn't here. A cart without a
  header has everything in bank 0, as Handy does for one it doesn't know.
  The EEPROM isn't here: the few games that save to one don't save.
- **The boot ROM.** Only the real one (CRC32 `0D973C9D`). Handy's
  replacement for it (`HLE_BIOS_*`) is gone.
- **The display.** Mikey's line DMA copies each line's 80 bytes into a
  copy of the LCD, and the line's 16 colours with them, instead of drawing
  into a host bitmap. A flipped screen is turned the right way as it's
  copied. There are two copies: the one being drawn, and the last
  finished one (`lynx_picture()`, `lynx_palette()`). When a picture is
  finished it's compared with the one before (until one differs after
  `lynx_picture_mark()`), so `lynx_picture_same()` says whether the last
  picture is still the one marked. The palette's writes are counted, so
  `lynx_palette_new()` gives the last picture's lines with a write between
  them and the line above; the others have the palette of the line above.
- **BLL .o files.** A file with "BS93" at its 6th byte is a program for
  RAM, as Handy's `CSystem` finds it (`HANDY_FILETYPE_HOMEBREW`): no
  cart, and after each reset the file goes into RAM 10 bytes below its
  load address with the rest of RAM 0 (`CRam::Reset`), the timers and
  display are set as `CMikie::PresetForHomebrew` sets them, and the CPU
  starts at the file's first byte (`home_reset()`). `lynx_load()` keeps a
  copy after the banks.
- **The sound.** Mikey's four audio timers run only when Handy's audio is on
  (`gAudioEnabled`, off in Handy until a front end turns it on), and here
  it stays off. `lynx_sound()` reads each channel's registers instead: its
  timer's rate, whether its shift register's taps repeat soon (a tone) or
  not (noise), and its volume and attenuation. A game that plays samples
  writes the channels' outputs itself (`AUDxOUTVAL`), thousands of times a
  second. With `lynx_dac_on(true)`, `mikie_UpdateSound()`, which Handy
  calls after each write to the audio registers, adds up the four outputs
  as Handy's mixer does (each with its stereo attenuation, left and right
  together) and, when that changes, gives it to the plugin's `lynx_dac()`
  with the clock (`lynx_clock()`: the CPU's cycles without the wraps
  `mikie_Update()` takes off). `lynx_dac()` is declared a leaf, so the CPU
  keeps its registers across the call.
- **Suzy.** A sprite's source line is decoded once, the first time it's
  drawn, into `dec_pix`, and each destination line is drawn from there.
  The cycles the decoding took are counted again for each line, as Handy's
  decoding it again would count them, so the CPU sleeps as long. The
  decoder (`susie_DecodeLine`) is `LineGetBits` and `LineGetPixel` as one
  loop with their state in locals, a packed run's pixels at once. The loop
  over a line's pixels is built once for each sprite type
  (`susie_DrawLineT`); with collision off (the sprite's or the system's),
  as almost every game draws, a lighter one does what
  `susie_ProcessPixelT` does to the screen (`susie_DrawLineQ`): a 1:1
  line is clipped to the screen first, and a scaled line goes to a
  function for its type that takes each source pixel's run of
  destination pixels at once (`susie_DrawScaledT`), unclipped when a
  shrunk line lands on screen whole. Locals that were `static` in
  `PaintSprites` are plain locals, except the two that carry from one
  sprite to the next.
- **Gone.** Save states, the debugger, `gError` messages, ComLynx's
  callback, the blip_buf mixer, the frame skip and the libretro glue.
- **Counts.** `lynx_counts` (instructions, sprites, pixels, Mikey's
  updates) counts only when built with `HANDY_COUNTS`, for the tests.

## Checked against Handy

The plugin's Lynx and libretro-handy's own (built as C++, its audio off,
with the same script of buttons) were run side by side on nine games for 3,600 TV frames each: the
65C02 instructions, Suzy's pixels and sprites and Mikey's updates in each
frame, and the pictures at five frames, were the same in every frame.

## NABU-RP's changes

The NABU-RP plugin (`napp/lynx/lynx.c`) has this copy from parrot-plugin-lynx
543854a (2026-12-21), altered again:

- `HANDY_HOT` is also the board's section when built for ARM (`__arm__`), and
  `system_peek`, `system_poke`, `mikie_UpdateSound` and `susie_LineGetBits`
  have it too: a plugin that is too big for SRAM has the rest in PSRAM.
- `HANDY_FAR`: the two copies of the LCD and their colours (`lcd`, `lcd_pal`)
  are in PSRAM on the board, out of SRAM, which is full.
