include_directories(${CMAKE_CURRENT_LIST_DIR})

# Absolute path to this (src/model) directory, captured at file scope where
# CMAKE_CURRENT_LIST_DIR is correct. Inside a macro, CMAKE_CURRENT_LIST_DIR
# resolves to the CALLING model's dir, so we cannot use it there to locate
# BaseZ80's shared sources — use this captured variable instead. Child scopes
# created by add_subdirectory() inherit it.
set(_Z80_MODEL_DIR ${CMAKE_CURRENT_LIST_DIR})

include(${CMAKE_CURRENT_LIST_DIR}/version.cmake)

set(model_common_defines
  PICO_CORE0_STACK_SIZE=0x2000
  PICO_CORE1_STACK_SIZE=0x2000
  # Core 1 stack is in SCRATCH_X (8KB max). The inline physical read
  # functions expand z80_run's stack frame — if bus faults at 0x200821E8
  # recur, the inlining may need to be reduced.
)

set(model_common_src
)

# ---------------------------------------------------------------------------
# Shared macro for creating Z80 model targets.
# Creates 4 targets: 2 partitions × 2 debug variants.
#
# Arguments:
#   MODEL_NAME     — target name prefix (e.g. "BaseZ80", "SharpZ80", "AmstradZ80")
#   DRIVER_SOURCES — CMake list of driver .c files to include
#   DRIVER_DEFINES — CMake list of compile definitions for driver selection
#
# NOTE: Uses CMAKE_CURRENT_SOURCE_DIR (not CMAKE_CURRENT_LIST_DIR) because
# CMake macros resolve CMAKE_CURRENT_LIST_DIR to where the macro is DEFINED
# (this file), not where it's CALLED from (the model subdirectory).
# CMAKE_CURRENT_SOURCE_DIR correctly resolves to the add_subdirectory() path.
# ---------------------------------------------------------------------------
macro(add_z80_model_targets MODEL_NAME DRIVER_SOURCES DRIVER_DEFINES)

    string(TIMESTAMP PROJECT_DATE "%d/%m/%Y")

    # All Z80 models share BaseZ80's main.c. Reference it directly from the
    # BaseZ80 dir (via _Z80_MODEL_DIR) rather than via a per-model symlink:
    # symlinks don't survive a git checkout on Windows (they materialise as text
    # stubs containing the link target, which then fail to compile).
    set(_MODEL_SOURCES
        ${pZ80_common_src}
        ${DRIVER_SOURCES}
        ${model_common_src}
        ${_Z80_MODEL_DIR}/BaseZ80/main.c
    )

    # Version advances only when a file this model compiles has changed (version.cmake).
    tzpu_model_version(${CMAKE_CURRENT_SOURCE_DIR} PROJECT_VER
        SOURCES ${_MODEL_SOURCES}
        DEFINES ${model_common_defines} USE_STDIO ${DRIVER_DEFINES} DEBUG Z80_WITH_RESET_SIGNAL
        INPUTS  ${z80_pio} ${z80_amstrad_pio}
                ${_Z80_MODEL_DIR}/../../../Z80/sources/Z80.c
                ${_Z80_MODEL_DIR}/BaseZ80/main_memmap_partition_1.ld
                ${_Z80_MODEL_DIR}/BaseZ80/main_memmap_partition_2.ld
                ${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt
    )

    set(_MODEL_DEFINES
        ${model_common_defines}
        USE_STDIO
        ${DRIVER_DEFINES}
        DEBUG
        Z80_WITH_RESET_SIGNAL
        PROJECT_VER=${PROJECT_VER}
        PROJECT_DATE="${PROJECT_DATE}"
    )

    # Build stamp: regenerate build_info.h on EVERY build so the firmware always
    # carries a timestamp + git hash that changes whenever it is recompiled. This
    # is independent of the version.txt counter (which does not advance on a
    # driver-only incremental build), giving a reliable "which build is on the
    # device" signal in the boot banner.
    set(_buildinfo_dir ${CMAKE_CURRENT_BINARY_DIR}/buildinfo)
    add_custom_target(${MODEL_NAME}_buildinfo ALL
        COMMAND ${CMAKE_COMMAND} -E make_directory ${_buildinfo_dir}
        COMMAND ${CMAKE_COMMAND}
                -DOUTFILE=${_buildinfo_dir}/build_info.h
                -DSRCDIR=${CMAKE_SOURCE_DIR}
                -P ${_Z80_MODEL_DIR}/gen_build_info.cmake
        BYPRODUCTS ${_buildinfo_dir}/build_info.h
        COMMENT "Generating ${MODEL_NAME} build stamp"
        VERBATIM)

    # Inner macro for a single target variant.
    macro(_add_z80_variant TARGET_NAME LINKER_SCRIPT EXTRA_DEFINES)
        add_executable(${TARGET_NAME} ${_MODEL_SOURCES})
        add_dependencies(${TARGET_NAME} ${MODEL_NAME}_buildinfo)
        target_include_directories(${TARGET_NAME} PRIVATE ${_buildinfo_dir})
        pico_generate_pio_header(${TARGET_NAME} ${z80_pio})
        pico_generate_pio_header(${TARGET_NAME} ${z80_amstrad_pio})
        target_compile_definitions(${TARGET_NAME} PRIVATE
            ${_MODEL_DEFINES}
            ${EXTRA_DEFINES}
        )
        target_link_libraries(${TARGET_NAME}
            ${pZ80_common_libs}
            hardware_pio
        )
        target_link_options(${TARGET_NAME} PRIVATE
            -Wl,--no-gc-sections,--print-memory-usage
        )
        pico_enable_stdio_usb(${TARGET_NAME} 0)
        pico_enable_stdio_uart(${TARGET_NAME} 0)
        pico_set_linker_script(${TARGET_NAME}
            ${_Z80_MODEL_DIR}/BaseZ80/${LINKER_SCRIPT})
        pico_add_hex_output(${TARGET_NAME})
        pico_add_bin_output(${TARGET_NAME})
        pico_add_map_output(${TARGET_NAME})
    endmacro()

    # 4 variants: 2 partitions × 2 debug options.
    _add_z80_variant(${MODEL_NAME}_0x10020000
                     main_memmap_partition_1.ld "")
    _add_z80_variant(${MODEL_NAME}_0x10020000_DBGSH
                     main_memmap_partition_1.ld "INCLUDE_DBGSH")
    _add_z80_variant(${MODEL_NAME}_0x10520000
                     main_memmap_partition_2.ld "")
    _add_z80_variant(${MODEL_NAME}_0x10520000_DBGSH
                     main_memmap_partition_2.ld "INCLUDE_DBGSH")

endmacro()

# ---------------------------------------------------------------------------
# Shared macro for creating M6502 (pico6502) model targets.
#
# Deliberately mirrors add_z80_model_targets above so the two products stay in
# step: same version.txt handling, same build stamp, same linker-script and
# output conventions. The differences are only the ones that must differ —
# the common source list (pM6502_common_src), the PIO program (pM6502_pio),
# the library set (pM6502_common_libs) and the shared main.c, which lives in
# Base6502 rather than BaseZ80.
#
# There are 4 variants, as on the Z80 side: 2 partitions x 2 debug options. The debug shell is a
# single CPU-neutral dbgsh.c whose 6502 back end lives in its CPU operations table.
# ---------------------------------------------------------------------------
macro(add_m6502_model_targets MODEL_NAME DRIVER_SOURCES DRIVER_DEFINES)

    string(TIMESTAMP PROJECT_DATE "%d/%m/%Y")

    set(_M6502_SOURCES
        ${pM6502_common_src}
        ${DRIVER_SOURCES}
        ${model_common_src}
        ${_Z80_MODEL_DIR}/Base6502/main.c
    )

    # Version advances only when a file this model compiles has changed (version.cmake).
    tzpu_model_version(${CMAKE_CURRENT_SOURCE_DIR} PROJECT_VER
        SOURCES ${_M6502_SOURCES}
        DEFINES ${model_common_defines} USE_STDIO ${DRIVER_DEFINES} DEBUG TARGET_CPU_M6502
        INPUTS  ${pM6502_pio}
                ${_Z80_MODEL_DIR}/Base6502/main_memmap_partition_1.ld
                ${_Z80_MODEL_DIR}/Base6502/main_memmap_partition_2.ld
                ${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt
    )

    set(_M6502_DEFINES
        ${model_common_defines}
        USE_STDIO
        ${DRIVER_DEFINES}
        DEBUG
        TARGET_CPU_M6502          # Selects t_M6502CPU as t_CPU in include/cpu.h.
        PROJECT_VER=${PROJECT_VER}
        PROJECT_DATE="${PROJECT_DATE}"
    )

    set(_buildinfo_dir ${CMAKE_CURRENT_BINARY_DIR}/buildinfo)
    add_custom_target(${MODEL_NAME}_buildinfo ALL
        COMMAND ${CMAKE_COMMAND} -E make_directory ${_buildinfo_dir}
        COMMAND ${CMAKE_COMMAND}
                -DOUTFILE=${_buildinfo_dir}/build_info.h
                -DSRCDIR=${CMAKE_SOURCE_DIR}
                -P ${_Z80_MODEL_DIR}/gen_build_info.cmake
        BYPRODUCTS ${_buildinfo_dir}/build_info.h
        COMMENT "Generating ${MODEL_NAME} build stamp"
        VERBATIM)

    macro(_add_m6502_variant TARGET_NAME LINKER_SCRIPT EXTRA_DEFINES)
        add_executable(${TARGET_NAME} ${_M6502_SOURCES})
        add_dependencies(${TARGET_NAME} ${MODEL_NAME}_buildinfo)
        target_include_directories(${TARGET_NAME} PRIVATE ${_buildinfo_dir})
        pico_generate_pio_header(${TARGET_NAME} ${pM6502_pio})
        target_compile_definitions(${TARGET_NAME} PRIVATE
            ${_M6502_DEFINES}
            ${EXTRA_DEFINES}
        )
        target_link_libraries(${TARGET_NAME}
            ${pM6502_common_libs}
            hardware_pio
        )
        target_link_options(${TARGET_NAME} PRIVATE
            -Wl,--no-gc-sections,--print-memory-usage
        )
        # Round 6b: cross-TU inlining across the CPU hot boundary (M6502.c's run loop <->
        # M6502CPU.c's readByte/writeByte/fused-fetch/serve fast paths) via PARTIAL LTO - only
        # these two TUs carry LTO bytecode; every other object and the SDK libs link classically.
        # -O3 must be repeated at link time (that is where LTO optimizes); the RAM-section
        # attributes (__not_in_flash_func) are preserved through LTO.
        set_source_files_properties(
            ${_Z80_MODEL_DIR}/../M6502.c ${_Z80_MODEL_DIR}/../M6502CPU.c
            TARGET_DIRECTORY ${TARGET_NAME}
            PROPERTIES COMPILE_OPTIONS "-flto"
        )
        # The inline params are LTRANS-scoped: the LTO partition holds only the two CPU TUs, so
        # raising the growth caps lets the round-7 fast-path wrappers (~15 instructions each)
        # inline at all ~380 call sites in m6502_run without touching global codegen.
        target_link_options(${TARGET_NAME} PRIVATE -flto=auto -O3
            --param=inline-unit-growth=400
            --param=max-inline-insns-auto=250
            --param=large-function-growth=400)
        pico_enable_stdio_usb(${TARGET_NAME} 0)
        pico_enable_stdio_uart(${TARGET_NAME} 0)
        pico_set_linker_script(${TARGET_NAME}
            ${_Z80_MODEL_DIR}/Base6502/${LINKER_SCRIPT})
        pico_add_hex_output(${TARGET_NAME})
        pico_add_bin_output(${TARGET_NAME})
        pico_add_map_output(${TARGET_NAME})
    endmacro()

    # 4 variants: 2 partitions x 2 debug options, matching the Z80 models now that the debug shell
    # has a 6502 back end (see the CPU operations table at the bottom of dbgsh.c).
    _add_m6502_variant(${MODEL_NAME}_0x10020000 main_memmap_partition_1.ld "")
    _add_m6502_variant(${MODEL_NAME}_0x10020000_DBGSH main_memmap_partition_1.ld "INCLUDE_DBGSH")
    _add_m6502_variant(${MODEL_NAME}_0x10520000 main_memmap_partition_2.ld "")
    _add_m6502_variant(${MODEL_NAME}_0x10520000_DBGSH main_memmap_partition_2.ld "INCLUDE_DBGSH")

endmacro()

# ---------------------------------------------------------------------------
# Shared macro for creating M6809 (pico6809) model targets.
#
# Mirrors add_m6502_model_targets: same version.txt handling, build stamp, 4 variants (2 partitions x
# 2 debug options), linker-script and output conventions, and the partial LTO across the CPU hot
# boundary (M6809.c's interpreter <-> M6809CPU.c's per-cycle bus callback), and the bus engine's PIO
# header (M6809.pio, design-doc phase 5; M6809CPU_bus.inl includes M6809.pio.h).
# ---------------------------------------------------------------------------
macro(add_m6809_model_targets MODEL_NAME DRIVER_SOURCES DRIVER_DEFINES)

    string(TIMESTAMP PROJECT_DATE "%d/%m/%Y")

    set(_M6809_SOURCES
        ${pM6809_common_src}
        ${DRIVER_SOURCES}
        ${model_common_src}
        ${_Z80_MODEL_DIR}/Base6809/main.c
    )

    # Version advances only when a file this model compiles has changed (version.cmake).
    tzpu_model_version(${CMAKE_CURRENT_SOURCE_DIR} PROJECT_VER
        SOURCES ${_M6809_SOURCES}
        DEFINES ${model_common_defines} USE_STDIO ${DRIVER_DEFINES} DEBUG TARGET_CPU_M6809
        INPUTS  ${pM6809_pio}
                ${_Z80_MODEL_DIR}/Base6809/main_memmap_partition_1.ld
                ${_Z80_MODEL_DIR}/Base6809/main_memmap_partition_2.ld
                ${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt
    )

    set(_M6809_DEFINES
        ${model_common_defines}
        USE_STDIO
        ${DRIVER_DEFINES}
        DEBUG
        TARGET_CPU_M6809          # Selects t_M6809CPU as t_CPU in include/cpu.h.
        PROJECT_VER=${PROJECT_VER}
        PROJECT_DATE="${PROJECT_DATE}"
    )

    set(_buildinfo_dir ${CMAKE_CURRENT_BINARY_DIR}/buildinfo)
    add_custom_target(${MODEL_NAME}_buildinfo ALL
        COMMAND ${CMAKE_COMMAND} -E make_directory ${_buildinfo_dir}
        COMMAND ${CMAKE_COMMAND}
                -DOUTFILE=${_buildinfo_dir}/build_info.h
                -DSRCDIR=${CMAKE_SOURCE_DIR}
                -P ${_Z80_MODEL_DIR}/gen_build_info.cmake
        BYPRODUCTS ${_buildinfo_dir}/build_info.h
        COMMENT "Generating ${MODEL_NAME} build stamp"
        VERBATIM)

    macro(_add_m6809_variant TARGET_NAME LINKER_SCRIPT EXTRA_DEFINES)
        add_executable(${TARGET_NAME} ${_M6809_SOURCES})
        add_dependencies(${TARGET_NAME} ${MODEL_NAME}_buildinfo)
        target_include_directories(${TARGET_NAME} PRIVATE ${_buildinfo_dir})
        pico_generate_pio_header(${TARGET_NAME} ${pM6809_pio})
        target_compile_definitions(${TARGET_NAME} PRIVATE
            ${_M6809_DEFINES}
            ${EXTRA_DEFINES}
        )
        target_link_libraries(${TARGET_NAME}
            ${pM6809_common_libs}
            hardware_pio
        )
        target_link_options(${TARGET_NAME} PRIVATE
            -Wl,--no-gc-sections,--print-memory-usage
        )
        # Partial LTO over the two CPU translation units only, as for the 6502 (RAM-section attributes
        # survive LTO; -O3 must be repeated at link time).
        set_source_files_properties(
            ${_Z80_MODEL_DIR}/../M6809.c ${_Z80_MODEL_DIR}/../M6809CPU.c
            TARGET_DIRECTORY ${TARGET_NAME}
            PROPERTIES COMPILE_OPTIONS "-flto"
        )
        target_link_options(${TARGET_NAME} PRIVATE -flto=auto -O3)
        pico_enable_stdio_usb(${TARGET_NAME} 0)
        pico_enable_stdio_uart(${TARGET_NAME} 0)
        pico_set_linker_script(${TARGET_NAME}
            ${_Z80_MODEL_DIR}/Base6809/${LINKER_SCRIPT})
        pico_add_hex_output(${TARGET_NAME})
        pico_add_bin_output(${TARGET_NAME})
        pico_add_map_output(${TARGET_NAME})
    endmacro()

    _add_m6809_variant(${MODEL_NAME}_0x10020000 main_memmap_partition_1.ld "")
    _add_m6809_variant(${MODEL_NAME}_0x10020000_DBGSH main_memmap_partition_1.ld "INCLUDE_DBGSH")
    _add_m6809_variant(${MODEL_NAME}_0x10520000 main_memmap_partition_2.ld "")
    _add_m6809_variant(${MODEL_NAME}_0x10520000_DBGSH main_memmap_partition_2.ld "INCLUDE_DBGSH")

endmacro()

add_subdirectory(Bootloader)
add_subdirectory(BaseZ80)
add_subdirectory(SharpZ80)
add_subdirectory(AmstradZ80)
add_subdirectory(TatungZ80)
add_subdirectory(NabuZ80)
add_subdirectory(OpenZ80)

# pico6502 — the MOS 6502 / 6512 sibling of the Z80 models above. Tracked in the repository
# alongside them, so this is unconditional exactly like the Z80 models: a checkout missing the
# tree is a broken checkout and should fail loudly at configure time rather than silently
# producing a build with no 6502 targets.
add_subdirectory(Base6502)
add_subdirectory(BBC6502)
add_subdirectory(Apple6502)
add_subdirectory(Open6502)

# pico6809 — the Motorola MC6809 / Hitachi HD6309 sibling (design doc docs/PICO6809_DESIGN.md).
add_subdirectory(Base6809)
add_subdirectory(Dragon6809)
