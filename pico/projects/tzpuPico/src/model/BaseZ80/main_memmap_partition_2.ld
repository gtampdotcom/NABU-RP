/* Reserved at the top of PSRAM for logging that must survive a reset - see include/debug.h
   (DEBUG_PSRAM_ADDR 0x117EF000) and usb_bridge.c.  0x11800000 - 0x117EF000 = 68KB. */
PSRAM_INSTRUMENTATION_SIZE = 68K;

/* Based on GCC ARM embedded samples.
   Defines the following symbols for use by code:
    __exidx_start
    __exidx_end
    __etext
    __data_start__
    __preinit_array_start
    __preinit_array_end
    __init_array_start
    __init_array_end
    __fini_array_start
    __fini_array_end
    __data_end__
    __bss_start__
    __bss_end__
    __end__
    end
    __HeapLimit
    __StackLimit
    __StackTop
    __stack (== StackTop)
*/

MEMORY
{
    /* Partition 2: starts after bootloader (128K) + App1 (5MB) = offset 0x520000. */
    FLASH(rx) : ORIGIN = 0x10520000, LENGTH = (16 * 1024 * 1024) - 0x520000
    /* FLASH(rx) : ORIGIN = 0x10000000, LENGTH = (16 * 1024 * 1024) */
    PSRAM(rwx) : ORIGIN = 0x11000000, LENGTH = (8 * 1024 * 1024)
    /*PSRAM(rwx) : ORIGIN = 0x90000000, LENGTH = (8 * 1024 * 1024) */
    /* Core 0 stack at top of main RAM (8KB reserved). Original 4KB SCRATCH_Y
       was too small — deep SPI call chains + debugf sprintf overflowed.
       Core 1 gets the full 8KB high-speed SRAM for Z80 emulation performance. */
    RAM(rwx) : ORIGIN =  0x20000000, LENGTH = 512k - 8k
    SCRATCH_X(rwx) : ORIGIN = 0x20080000, LENGTH = 8k
    SCRATCH_Y(rwx) : ORIGIN = 0x2007E000, LENGTH = 8k
}

ENTRY(_entry_point)

SECTIONS
{
    .flash_begin : {
        __flash_binary_start = .;
    } > FLASH

    /* The bootrom will enter the image at the point indicated in your
       IMAGE_DEF, which is usually the reset handler of your vector table.

       The debugger will use the ELF entry point, which is the _entry_point
       symbol, and in our case is *different from the bootrom's entry point.*
       This is used to go back through the bootrom on debugger launches only,
       to perform the same initial flash setup that would be performed on a
       cold boot.
    */

    .text : {
        __logical_binary_start = .;
        KEEP (*(.vectors))
        KEEP (*(.binary_info_header))
        __binary_info_header_end = .;
        KEEP (*(.embedded_block))
        __embedded_block_end = .;
        KEEP (*(.reset))
        /* TODO revisit this now memset/memcpy/float in ROM */
        /* bit of a hack right now to exclude all floating point and time critical (e.g. memset, memcpy) code from
         * FLASH ... we will include any thing excluded here in .data below by default */
        *(.init)
        *libgcc.a:cmse_nonsecure_call.o
        *(EXCLUDE_FILE(*libgcc.a: *libc.a:*lib_a-mem*.o *libm.a: *../../../Z80/libZ80.a:*) .text*)
        *(.fini)
        /* Pull all c'tors into .text */
        *crtbegin.o(.ctors)
        *crtbegin?.o(.ctors)
        *(EXCLUDE_FILE(*crtend?.o *crtend.o) .ctors)
        *(SORT(.ctors.*))
        *(.ctors)
        /* Followed by destructors */
        *crtbegin.o(.dtors)
        *crtbegin?.o(.dtors)
        *(EXCLUDE_FILE(*crtend?.o *crtend.o) .dtors)
        *(SORT(.dtors.*))
        *(.dtors)

        . = ALIGN(4);
        /* preinit data */
        PROVIDE_HIDDEN (__preinit_array_start = .);
        KEEP(*(SORT(.preinit_array.*)))
        KEEP(*(.preinit_array))
        PROVIDE_HIDDEN (__preinit_array_end = .);

        . = ALIGN(4);
        /* init data */
        PROVIDE_HIDDEN (__init_array_start = .);
        KEEP(*(SORT(.init_array.*)))
        KEEP(*(.init_array))
        PROVIDE_HIDDEN (__init_array_end = .);

        . = ALIGN(4);
        /* finit data */
        PROVIDE_HIDDEN (__fini_array_start = .);
        *(SORT(.fini_array.*))
        *(.fini_array)
        PROVIDE_HIDDEN (__fini_array_end = .);

        *(.eh_frame*)
        . = ALIGN(4);
    } > FLASH

    /* Note the boot2 section is optional, and should be discarded if there is
       no reference to it *inside* the binary, as it is not called by the
       bootrom. (The bootrom performs a simple best-effort XIP setup and
       leaves it to the binary to do anything more sophisticated.) However
       there is still a size limit of 256 bytes, to ensure the boot2 can be
       stored in boot RAM.

       Really this is a "XIP setup function" -- the name boot2 is historic and
       refers to its dual-purpose on RP2040, where it also handled vectoring
       from the bootrom into the user image.
    */

/*
    .boot2 : {
        __boot2_start__ = .;
        *(.boot2)
        __boot2_end__ = .;
    } > FLASH

    ASSERT(__boot2_end__ - __boot2_start__ <= 256,
        "ERROR: Pico second stage bootloader must be no more than 256 bytes in size")
*/

    .rodata : {
        *(EXCLUDE_FILE(*libgcc.a: *libc.a:*lib_a-mem*.o *libm.a: *../../../Z80/libZ80.a:*) .rodata*)
        *(.srodata*)
        . = ALIGN(4);
        *(SORT_BY_ALIGNMENT(SORT_BY_NAME(.flashdata*)))
        . = ALIGN(4);
    } > FLASH

    .ARM.extab :
    {
        *(.ARM.extab* .gnu.linkonce.armextab.*)
    } > FLASH

    __exidx_start = .;
    .ARM.exidx :
    {
        *(.ARM.exidx* .gnu.linkonce.armexidx.*)
    } > FLASH
    __exidx_end = .;

    /* Machine inspectable binary information */
    . = ALIGN(4);
    __binary_info_start = .;
    .binary_info :
    {
        KEEP(*(.binary_info.keep.*))
        *(.binary_info.*)
    } > FLASH
    __binary_info_end = .;
    . = ALIGN(4);

    .psram (NOLOAD) : {
	    __psram__ = .;
	    . = ALIGN(4);
	    *(.psram*)
    } > PSRAM

    .ram_vector_table (NOLOAD): {
        *(.ram_vector_table)
    } > RAM

    .uninitialized_data (NOLOAD): {
        . = ALIGN(4);
        *(.uninitialized_data*)
    } > RAM

    /* Plugins: what is only in RAM while it runs. All of them have the same place there, and their code and data
       come from flash when one is started (NabuConsole.c). No file but theirs, so no refs from one to the other. The
       names of the sections make the linker's symbols: __load_start_plugin_nes and so on. */
    OVERLAY : NOCROSSREFS
    {
        .plugin_sega {
            __plugin_sega = .;
            *NabuSega.c*.o*(.time_critical*)
            *NabuSega.c*.o*(.data*)
            . = ALIGN(8);
        }
        .plugin_nes {
            __plugin_nes = .;
            *NabuNes.c*.o*(.time_critical*)
            *NabuNes.c*.o*(.data*)
            . = ALIGN(8);
        }
        .plugin_pce {
            __plugin_pce = .;
            *NabuPce.c*.o*(.time_critical*)
            *NabuPce.c*.o*(.data*)
            . = ALIGN(8);
        }
        .plugin_vec {
            __plugin_vec = .;
            *NabuVec.c*.o*(.time_critical*)
            *NabuVec.c*.o*(.data*)
            . = ALIGN(8);
        }
        .plugin_gal {
            __plugin_gal = .;
            *NabuGal.c*.o*(.time_critical*)
            *NabuGal.c*.o*(.data*)
            . = ALIGN(8);
        }
        .plugin_msx2 {
            __plugin_msx2 = .;
            *NabuMsx2.c*.o*(.time_critical*)
            *NabuMsx2Disk.c*.o*(.time_critical*)
            *NabuMsx2.c*.o*(.data*)
            . = ALIGN(8);
        }
        .plugin_agi {
            __plugin_agi = .;
            *NabuAgi.c*.o*(.time_critical*)
            *NabuAgi.c*.o*(.data*)
            . = ALIGN(8);
        }
        .plugin_sci {
            __plugin_sci = .;
            *NabuSci.c*.o*(.time_critical*)
            *NabuSci.c*.o*(.data*)
            . = ALIGN(8);
        }
        .plugin_gb {
            __plugin_gb = .;
            *NabuGb.c*.o*(.time_critical*)
            *NabuGb.c*.o*(.data*)
            . = ALIGN(8);
        }
        .plugin_snes {
            __plugin_snes = .;
            *NabuSnes.c*.o*(.time_critical*)
            *NabuSnes.c*.o*(.data*)
            . = ALIGN(8);
        }
        .plugin_awe {
            __plugin_awe = .;
            *NabuAwe.c*.o*(.time_critical*)
            *NabuAwe.c*.o*(.data*)
            . = ALIGN(8);
        }
        .plugin_doom {
            __plugin_doom = .;
            *NabuDoom.c*.o*(.time_critical*)
            *NabuDoom.c*.o*(.data*)
            . = ALIGN(8);
        }
        .plugin_web {
            __plugin_web = .;
            *NabuWeb.c*.o*(.time_critical*)
            *NabuWeb.c*.o*(.data*)
            . = ALIGN(8);
        }
        .plugin_video {
            __plugin_video = .;
            *NabuVideo.c*.o*(.time_critical*)
            *NabuVideo.c*.o*(.data*)
            . = ALIGN(8);
        }
        .plugin_ti {
            __plugin_ti = .;
            *NabuTi.c*.o*(.time_critical*)
            *NabuTi.c*.o*(.data*)
            . = ALIGN(8);
        }
        .plugin_gaunt {
            __plugin_gaunt = .;
            *NabuGaunt.c*.o*(.time_critical*)
            *NabuGaunt.c*.o*(.data*)
            . = ALIGN(8);
        }
        .plugin_c64 {
            __plugin_c64 = .;
            *NabuC64.c*.o*(.time_critical*)
            *NabuC64.c*.o*(.data*)
            . = ALIGN(8);
        }
        .plugin_a26 {
            __plugin_a26 = .;
            *NabuA26.c*.o*(.time_critical*)
            *NabuA26.c*.o*(.data*)
            . = ALIGN(8);
        }
        .plugin_xt {
            __plugin_xt = .;
            *NabuXt.c*.o*(.time_critical*)
            *NabuXt.c*.o*(.data*)
            . = ALIGN(8);
        }
        .plugin_scumm {
            __plugin_scumm = .;
            *NabuScumm.c*.o*(.time_critical*)
            *NabuScumm.c*.o*(.data*)
            . = ALIGN(8);
        }
    } > RAM AT> FLASH

    .pluginbss_sega __plugin_sega + SIZEOF(.plugin_sega) (NOLOAD) : {
        __pluginbss_sega = .;
        *NabuSega.c*.o*(.bss* COMMON)
        . = ALIGN(8);
        __pluginbss_sega_end = .;
    } > RAM
    .pluginbss_nes __plugin_nes + SIZEOF(.plugin_nes) (NOLOAD) : {
        __pluginbss_nes = .;
        *NabuNes.c*.o*(.bss* COMMON)
        . = ALIGN(8);
        __pluginbss_nes_end = .;
    } > RAM
    .pluginbss_pce __plugin_pce + SIZEOF(.plugin_pce) (NOLOAD) : {
        __pluginbss_pce = .;
        *NabuPce.c*.o*(.bss* COMMON)
        . = ALIGN(8);
        __pluginbss_pce_end = .;
    } > RAM
    .pluginbss_vec __plugin_vec + SIZEOF(.plugin_vec) (NOLOAD) : {
        __pluginbss_vec = .;
        *NabuVec.c*.o*(.bss* COMMON)
        . = ALIGN(8);
        __pluginbss_vec_end = .;
    } > RAM
    .pluginbss_gal __plugin_gal + SIZEOF(.plugin_gal) (NOLOAD) : {
        __pluginbss_gal = .;
        *NabuGal.c*.o*(.bss* COMMON)
        . = ALIGN(8);
        __pluginbss_gal_end = .;
    } > RAM
    .pluginbss_msx2 __plugin_msx2 + SIZEOF(.plugin_msx2) (NOLOAD) : {
        __pluginbss_msx2 = .;
        *NabuMsx2.c*.o*(.bss* COMMON)
        . = ALIGN(8);
        __pluginbss_msx2_end = .;
    } > RAM
    .pluginbss_agi __plugin_agi + SIZEOF(.plugin_agi) (NOLOAD) : {
        __pluginbss_agi = .;
        *NabuAgi.c*.o*(.bss* COMMON)
        . = ALIGN(8);
        __pluginbss_agi_end = .;
    } > RAM
    .pluginbss_sci __plugin_sci + SIZEOF(.plugin_sci) (NOLOAD) : {
        __pluginbss_sci = .;
        *NabuSci.c*.o*(.bss* COMMON)
        . = ALIGN(8);
        __pluginbss_sci_end = .;
    } > RAM
    .pluginbss_gb __plugin_gb + SIZEOF(.plugin_gb) (NOLOAD) : {
        __pluginbss_gb = .;
        *NabuGb.c*.o*(.bss* COMMON)
        . = ALIGN(8);
        __pluginbss_gb_end = .;
    } > RAM
    .pluginbss_snes __plugin_snes + SIZEOF(.plugin_snes) (NOLOAD) : {
        __pluginbss_snes = .;
        *NabuSnes.c*.o*(.bss* COMMON)
        . = ALIGN(8);
        __pluginbss_snes_end = .;
    } > RAM
    .pluginbss_awe __plugin_awe + SIZEOF(.plugin_awe) (NOLOAD) : {
        __pluginbss_awe = .;
        *NabuAwe.c*.o*(.bss* COMMON)
        . = ALIGN(8);
        __pluginbss_awe_end = .;
    } > RAM
    .pluginbss_doom __plugin_doom + SIZEOF(.plugin_doom) (NOLOAD) : {
        __pluginbss_doom = .;
        *NabuDoom.c*.o*(.bss* COMMON)
        . = ALIGN(8);
        __pluginbss_doom_end = .;
    } > RAM
    .pluginbss_web __plugin_web + SIZEOF(.plugin_web) (NOLOAD) : {
        __pluginbss_web = .;
        *NabuWeb.c*.o*(.bss* COMMON)
        . = ALIGN(8);
        __pluginbss_web_end = .;
    } > RAM
    .pluginbss_video __plugin_video + SIZEOF(.plugin_video) (NOLOAD) : {
        __pluginbss_video = .;
        *NabuVideo.c*.o*(.bss* COMMON)
        . = ALIGN(8);
        __pluginbss_video_end = .;
    } > RAM
    .pluginbss_ti __plugin_ti + SIZEOF(.plugin_ti) (NOLOAD) : {
        __pluginbss_ti = .;
        *NabuTi.c*.o*(.bss* COMMON)
        . = ALIGN(8);
        __pluginbss_ti_end = .;
    } > RAM
    .pluginbss_gaunt __plugin_gaunt + SIZEOF(.plugin_gaunt) (NOLOAD) : {
        __pluginbss_gaunt = .;
        *NabuGaunt.c*.o*(.bss* COMMON)
        . = ALIGN(8);
        __pluginbss_gaunt_end = .;
    } > RAM
    .pluginbss_c64 __plugin_c64 + SIZEOF(.plugin_c64) (NOLOAD) : {
        __pluginbss_c64 = .;
        *NabuC64.c*.o*(.bss* COMMON)
        . = ALIGN(8);
        __pluginbss_c64_end = .;
    } > RAM
    .pluginbss_a26 __plugin_a26 + SIZEOF(.plugin_a26) (NOLOAD) : {
        __pluginbss_a26 = .;
        *NabuA26.c*.o*(.bss* COMMON)
        . = ALIGN(8);
        __pluginbss_a26_end = .;
    } > RAM
    .pluginbss_xt __plugin_xt + SIZEOF(.plugin_xt) (NOLOAD) : {
        __pluginbss_xt = .;
        *NabuXt.c*.o*(.bss* COMMON)
        . = ALIGN(8);
        __pluginbss_xt_end = .;
    } > RAM
    .pluginbss_scumm __plugin_scumm + SIZEOF(.plugin_scumm) (NOLOAD) : {
        __pluginbss_scumm = .;
        *NabuScumm.c*.o*(.bss* COMMON)
        . = ALIGN(8);
        __pluginbss_scumm_end = .;
    } > RAM
    __plugin_end = MAX(__pluginbss_msx2_end, MAX(MAX(MAX(MAX(MAX(__pluginbss_sega_end, __pluginbss_nes_end), __pluginbss_pce_end), __pluginbss_vec_end), __pluginbss_gal_end), MAX(MAX(__pluginbss_agi_end, __pluginbss_gb_end), MAX(MAX(__pluginbss_sci_end, __pluginbss_snes_end), MAX(__pluginbss_scumm_end, MAX(__pluginbss_awe_end, MAX(__pluginbss_doom_end, MAX(__pluginbss_web_end, MAX(__pluginbss_video_end, MAX(__pluginbss_ti_end, MAX(__pluginbss_gaunt_end, MAX(__pluginbss_c64_end, MAX(__pluginbss_a26_end, __pluginbss_xt_end)))))))))))));

    .data __plugin_end : {
        __data_start__ = .;
        *(vtable)
	__data_vtable_end__ = .;

        *(.time_critical*)
	__data_timecritical_end__ = .;

        /* remaining .text and .rodata; i.e. stuff we exclude above because we want it in RAM */
        *(.text*)
        . = ALIGN(4);
	__data_text_end__ = .;

        *(.rodata*)
        . = ALIGN(4);
	__data_ro_end__ = .;

        *(.data*)
        *(.sdata*)
        . = ALIGN(4);
	__data_sodata_end__ = .;

        *(.after_data.*)
        . = ALIGN(4);
	__data_afterdata_end__ = .;

        /* preinit data */
        PROVIDE_HIDDEN (__mutex_array_start = .);
        KEEP(*(SORT(.mutex_array.*)))
        KEEP(*(.mutex_array))
        PROVIDE_HIDDEN (__mutex_array_end = .);
	__data_preinit_end__ = .;

        *(.jcr)
        . = ALIGN(4);
	__data_block_end__ = .;
    } > RAM AT> FLASH

    /* libZ80.a section to be copied to RAM from Flash */
    .libz80_data : {
        __libz80_data_start__ = .;
        *../../../Z80/libZ80.a:(.text .text.* .rodata .rodata.* .data .data.*)
        . = ALIGN(4);
        __libz80_data_end__ = .;
    } > RAM AT> FLASH
    __libz80_data_loadaddr__ = LOADADDR(.libz80_data);

    .tdata : {
        . = ALIGN(4);
		*(.tdata .tdata.* .gnu.linkonce.td.*)
        /* All data end */
        __tdata_end = .;
    } > RAM AT> FLASH
    PROVIDE(__data_end__ = .);

    /* __etext is (for backwards compatibility) the name of the .data init source pointer (...) */
    __etext = LOADADDR(.data);

    .tbss (NOLOAD) : {
        . = ALIGN(4);
        __bss_start__ = .;
        __tls_base = .;
        *(.tbss .tbss.* .gnu.linkonce.tb.*)
        *(.tcommon)

        __tls_end = .;
    } > RAM

    .bss (NOLOAD) : {
        . = ALIGN(4);
	__data_bss_start = .;
        __tbss_end = .;

        *(SORT_BY_ALIGNMENT(SORT_BY_NAME(.bss*)))
        *(COMMON)
        PROVIDE(__global_pointer$ = . + 2K);
        *(.sbss*)
        . = ALIGN(4);
	__data_bss_end = .;
        __bss_end__ = .;
    } > RAM

    .heap (NOLOAD):
    {
        __end__ = .;
	__data_heap_start = .;
        end = __end__;
        KEEP(*(.heap*))
        /* historically on GCC sbrk was growing past __HeapLimit to __StackLimit, however
           to be more compatible, we now set __HeapLimit explicitly to where the end of the heap is */
        /* The TOP of PSRAM is instrumentation, not heap: the debug ring at 0x117EF000 (64KB + header), the
           boot log at 0x117FF000 and the fault diagnostics at 0x117FFF00 all survive a watchdog reset and
           are addressed absolutely.  Handing that range to malloc means an allocation can be given memory
           the logger is already using - and the first write to it corrupts the very log you would use to
           work out what happened.  Keep the heap below it. */
        . = ORIGIN(PSRAM) + LENGTH(PSRAM) - PSRAM_INSTRUMENTATION_SIZE;
        __HeapLimit = .;
	__data_heap_end = .;
    } > PSRAM

    /* Start and end symbols must be word-aligned */
    .scratch_x : {
        __scratch_x_start__ = .;
        *(.scratch_x.*)
        . = ALIGN(4);
        __scratch_x_end__ = .;
    } > SCRATCH_X AT > FLASH
    __scratch_x_source__ = LOADADDR(.scratch_x);

    .scratch_y : {
        __scratch_y_start__ = .;
        *(.scratch_y.*)
        . = ALIGN(4);
        __scratch_y_end__ = .;
    } > SCRATCH_Y AT > FLASH
    __scratch_y_source__ = LOADADDR(.scratch_y);

    /* .stack*_dummy section doesn't contains any symbols. It is only
     * used for linker to calculate size of stack sections, and assign
     * values to stack symbols later
     *
     * stack1 section may be empty/missing if platform_launch_core1 is not used */

    /* by default we put core 0 stack at the end of scratch Y, so that if core 1
     * stack is not used then all of SCRATCH_X is free.
     */
    .stack1_dummy (NOLOAD):
    {
        *(.stack1*)
    } > SCRATCH_X
    .stack_dummy (NOLOAD):
    {
        KEEP(*(.stack*))
    } > SCRATCH_Y

    .flash_end : {
        KEEP(*(.embedded_end_block*))
        PROVIDE(__flash_binary_end = .);
    } > FLASH =0xaa

    /* stack limit is poorly named, but historically is maximum heap ptr */
    __RAMLimit = ORIGIN(RAM) + LENGTH(RAM);
    __StackLimit = ORIGIN(PSRAM) + LENGTH(PSRAM);
    __StackOneTop = ORIGIN(SCRATCH_X) + LENGTH(SCRATCH_X);
    __StackTop = ORIGIN(SCRATCH_Y) + LENGTH(SCRATCH_Y);
    __StackOneBottom = __StackOneTop - SIZEOF(.stack1_dummy);
    __StackBottom = __StackTop - SIZEOF(.stack_dummy);
    PROVIDE(__stack = __StackTop);

    /* picolibc and LLVM */
    PROVIDE (__heap_start = __end__);
    PROVIDE (__heap_end = __HeapLimit);
    PROVIDE( __tls_align = MAX(ALIGNOF(.tdata), ALIGNOF(.tbss)) );
    PROVIDE( __tls_size_align = (__tls_size + __tls_align - 1) & ~(__tls_align - 1));
    PROVIDE( __arm32_tls_tcb_offset = MAX(8, __tls_align) );

    /* llvm-libc */
    PROVIDE (_end = __end__);
    PROVIDE (__llvm_libc_heap_limit = __HeapLimit);

    /* Check if data + heap + stack exceeds RAM limit */
    ASSERT(__StackLimit >= __HeapLimit, "PSRAM overflowed")
    ASSERT(__RAMLimit >= 0x20010000, "BSS overflows")

    ASSERT( __binary_info_header_end - __logical_binary_start <= 1024, "Binary info must be in first 1024 bytes of the binary")
    ASSERT( __embedded_block_end - __logical_binary_start <= 4096, "Embedded block must be in first 4096 bytes of the binary")

    /* todo assert on extra code */
}
