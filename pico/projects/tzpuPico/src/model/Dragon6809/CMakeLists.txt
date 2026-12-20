# Dragon6809 — the pico6809 for the Dragon 32 / Dragon 64 (docs/PICO6809_DESIGN.md, phase 7): the
# Dragon persona (drivers/Dragon/Dragon.c - physical and virtual bus modes, SAM / PIA1 tracking, the
# Dragon 64's ROM switch) with its virtual devices: the DragonDOS controller (WD2797 + drive latch + DOS
# ROM, .vdk / .dsk images on the SD card) and the cassette (.cas play / record). Open6809 is kept, so a
# Dragon6809 board also runs the generic persona.
#
# The drivers are #included insitu by M6809CPU.c (as the Z80 and 6502 drivers are), so it is the DEFINE
# that matters here rather than a source file entry. The WD177x chip model (the DragonDOS WD2797) and its
# disc image media are common pico6809 sources (src/CMakeLists.txt) - Base6809 boards carry them for the
# WD2797 catalogue device.
add_m6809_model_targets(Dragon6809
    ""
    "INCLUDE_OPEN6809_DRIVERS;INCLUDE_DRAGON6809_DRIVERS"
)
