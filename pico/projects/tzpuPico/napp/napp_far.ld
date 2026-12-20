/* napp_far.ld - a native program too big for SRAM, in two parts (NabuApp.h NAPP_F_FAR): the image in SRAM (its
   __func_in_RAM code, data and bss), the far part in PSRAM (the rest of the code, the constants, the .psram arrays),
   as the firmware has them in SRAM and flash. build.sh links it three times (each part moved apart from the other)
   and mknap.py finds the words that moved with each. Copyright (c) 2026 NABU persona contributors.
   GNU General Public License v3.0. */
ENTRY(napp_main)
SECTIONS
{
    . = NAPP_BASE;
    .text : {
        __image_start = .;
        KEEP(*(.napp_entry))
        *(.time_critical*)
        . = ALIGN(4);
    }
    .data : {
        *(.data*)
        . = ALIGN(4);
    }
    __image_end = .;
    .bss (NOLOAD) : {
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
    }
    __bss_end = .;
    . = NAPP_FAR;
    .far : {
        __far_start = .;
        *(.text*)
        *(.rodata*)
        . = ALIGN(4);
    }
    __far_end = .;
    .farbss (NOLOAD) : {
        *(.psram*)
        . = ALIGN(4);
    }
    __farbss_end = .;
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment) *(.note*) }
}
