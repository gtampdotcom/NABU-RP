# BaseZ80 — vanilla Z80 replacement, no machine-specific drivers.
# Future drivers from drivers/Other/ would be added here.
add_z80_model_targets(BaseZ80
    "${pZ80_drivers_other_src}"
    ""
)
