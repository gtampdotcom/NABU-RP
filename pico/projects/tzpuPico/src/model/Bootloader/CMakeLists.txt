
foreach(target Bootloader)
  add_executable(${target}
    ${bootloader_common_src}
    ${model_common_src}
    Bootloader.c
  )

  #pico_generate_pio_header(${target} ${blink_pio})
  #pico_generate_pio_header(${target} ${z80_pio})

  target_link_libraries(${target}
    ${pico_common_libs}
  )

  pico_enable_stdio_usb(${target} 0)
  pico_enable_stdio_uart(${target} 0)

  # create map/bin/hex file etc.
  pico_add_extra_outputs(${target})

  # Add linker script
  pico_set_linker_script(${target} ${CMAKE_CURRENT_SOURCE_DIR}/Bootloader_memmap.ld)

endforeach()

# Version advances only when a file the bootloader compiles has changed (../version.cmake).
tzpu_model_version(${CMAKE_CURRENT_LIST_DIR} PROJECT_VER
    SOURCES ${bootloader_common_src} ${model_common_src} ${CMAKE_CURRENT_LIST_DIR}/Bootloader.c
    DEFINES ${model_common_defines} USE_STDIO DEBUG BOOTLOADER=1 BOOTLOADER_DEBUG=1
    INPUTS  ${CMAKE_CURRENT_LIST_DIR}/Bootloader_memmap.ld ${CMAKE_CURRENT_LIST_DIR}/CMakeLists.txt
)

string(TIMESTAMP PROJECT_DATE "%d/%m/%Y")

set(Bootloader_defines
  ${model_common_defines}
  USE_STDIO
  DEBUG
  BOOTLOADER=1
  BOOTLOADER_DEBUG=1
  PROJECT_VER=${PROJECT_VER}
  PROJECT_DATE="${PROJECT_DATE}"
)
  #BOOTLOADER_DEBUG=1

target_compile_definitions(Bootloader PRIVATE
  ${Bootloader_defines}
)

