# Apple6502 — the Apple-machines build of the pico6502.
# The vanilla core plus the Apple machine drivers (the house model: the build variant carries the
# drivers, the DRIVER selected in config.json carries the machine knowledge). INCLUDE_APPLE_DRIVERS adds:
#   AppleI  drivers/Apple/AppleI.c — the Apple I (and its replicas): the machine's map for the bus
#           engine (I/O window $C000-$DFFF, CPU-owned RAM $0000-$7FFF), virtual ROM overlays (Woz
#           monitor, Integer BASIC ...) and a virtual PIA terminal on a USB serial port
#           (physical / virtual / mirror).
# Without a machine driver selected this build behaves exactly like Base6502. Like every machine
# target it keeps a wide RAM margin: the device framework gets the "small" tier.
add_m6502_model_targets(Apple6502
    ""
    "INCLUDE_OPEN6502_DRIVERS;INCLUDE_APPLE_DRIVERS;TARGET_MODEL_APPLE"
)
