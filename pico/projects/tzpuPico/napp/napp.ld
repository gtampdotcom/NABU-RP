/* napp.ld - a native program for the NABU picoZ80: one image, linked at NAPP_BASE (build.sh links it twice, at two
   bases, and mknap.py finds the words that differ: the relocations). Copyright (c) 2026 NABU persona contributors.
   GNU General Public License v3.0. */
ENTRY(napp_main)
SECTIONS
{
    . = NAPP_BASE;
    .text : {
        __image_start = .;
        KEEP(*(.napp_entry))
        *(.text*)
        *(.time_critical*)          /* A firmware driver's hot code (NAPP_PLUGIN): all of it is in SRAM or not. */
        *(.rodata*)
        . = ALIGN(4);
    }
    .data : {
        *(.data*)
        . = ALIGN(4);
    }
    __image_end = .;
    .bss (NOLOAD) : {
        *(.bss*)
        *(.psram*)                  /* The firmware's "not in SRAM" (NabuPic.inl's): zeroed with the rest. */
        *(COMMON)
        . = ALIGN(4);
    }
    __bss_end = .;
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment) *(.note*) }
}
