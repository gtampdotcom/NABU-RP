# Base6502 — vanilla MOS 6502 / 6512 replacement, no machine-specific drivers.
# Future 6502 machine drivers (drivers/<vendor>/) would be added as the first argument,
# following the pattern used by SharpZ80 / AmstradZ80 / TatungZ80 on the Z80 side.
# Open6502 is the generic/experimenter persona - a vanilla 6502 with no machine-specific hardware.
# It is compiled in by default because it is the persona an Apple I replica, a BBC Model B and a BBC
# Master all use today, none of them having a driver of its own yet.
#
# The driver is #included insitu by M6502CPU.c (as the Z80 drivers are), so it is the DEFINE that
# matters here rather than a source file entry.
add_m6502_model_targets(Base6502
    ""
    "INCLUDE_OPEN6502_DRIVERS"
)
