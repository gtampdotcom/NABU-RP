# BBC6502 — the Acorn-machines build of the pico6502.
# Identical vanilla core and defaults to Base6502; the ONLY difference is which machine DRIVERS
# are compiled in (the house model: the build variant carries drivers + common defaults, the
# DRIVER selected in config.json carries the machine knowledge). INCLUDE_ACORN_DRIVERS adds:
#   BBC-B   drivers/Acorn/BBCModelB.c — Model B bus tuning proven in the 2026-09 speed
#           campaign (I/O $FC00-$FEFF, shadow-write $0000-$7FFF, ROMSEL $FE30/$FFF0 ->
#           $8000-$BFFF, burst 6), every value config-overridable per machine.
# A future BBC Master (65C12, shadow RAM, different paging) becomes another driver here, never
# a conditional in BBC-B. Without a machine driver selected this build behaves exactly like
# Base6502: unknown map, no speculation, bus-correct on any 6502 host.
add_m6502_model_targets(BBC6502
    ""
    "INCLUDE_OPEN6502_DRIVERS;INCLUDE_ACORN_DRIVERS;TARGET_MODEL_BBC"
)
