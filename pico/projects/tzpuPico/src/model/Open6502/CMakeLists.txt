# Open6502 — the 6502 counterpart of OpenZ80: no host machine at all. The user describes their own
# board (development board, single-board computer, breadboard build) in config.json - the memory map,
# the bus tuning, the ROM images - and wires up catalogue devices (devices.c: CTC/PIO/8253/8255/ACIA/
# 8251/DART/RTC/printer, plus the 6502-bus MC6854/WD1770/I8271) to build the peripherals it lacks.
#
# Only the generic Open6502 persona is compiled in - no machine drivers. With no machine knowledge to
# protect, the RAM a machine target keeps in reserve is given to the device framework instead: this
# target gets the deepest device tier ("open-6502" in include/devices.h).
#
# Base6502 is deliberately kept separate: it is the vanilla core for 6502 work and will diverge from
# this experimenter target.
add_m6502_model_targets(Open6502
    ""
    "INCLUDE_OPEN6502_DRIVERS;TARGET_MODEL_OPEN"
)
