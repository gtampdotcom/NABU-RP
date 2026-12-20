# Base6809 — vanilla Motorola MC6809 / Hitachi HD6309 replacement (pico6809), no machine-specific
# drivers. Open6809 is the generic/experimenter persona - a plain 6809 with no machine-specific
# hardware, the persona of any host without a driver of its own (the Dragon will get Dragon6809).
#
# The driver is #included insitu by M6809CPU.c (as the Z80 and 6502 drivers are), so it is the DEFINE
# that matters here rather than a source file entry.
add_m6809_model_targets(Base6809
    ""
    "INCLUDE_OPEN6809_DRIVERS"
)
