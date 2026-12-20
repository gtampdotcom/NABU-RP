
include_directories(${CMAKE_CURRENT_LIST_DIR} ${CMAKE_CURRENT_LIST_DIR}/include ${CMAKE_CURRENT_LIST_DIR}/drivers/NABU)

set(pZ80_common_src
	${CMAKE_CURRENT_LIST_DIR}/Z80CPU.c
	${CMAKE_CURRENT_LIST_DIR}/FSPI.c
	${CMAKE_CURRENT_LIST_DIR}/ESP.c
	${CMAKE_CURRENT_LIST_DIR}/usb_bridge.c
	${CMAKE_CURRENT_LIST_DIR}/usb_descriptor.c
	${CMAKE_CURRENT_LIST_DIR}/psram.c
	${CMAKE_CURRENT_LIST_DIR}/cJSON.c
	${CMAKE_CURRENT_LIST_DIR}/devices.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Z80DMA.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Z80CTC.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Z80PIO.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/PIT8253.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/PPI8255.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/WD1773.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Z80SIO.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Centronics.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/MSM5832.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/I8251.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/MC6850.c
	${CMAKE_CURRENT_LIST_DIR}/FaultHandlers.c
	${CMAKE_CURRENT_LIST_DIR}/pcprof.c
	${CMAKE_CURRENT_LIST_DIR}/dbgsh.c
)

set(pZ80_drivers_sharp_src
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/MZ700.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/MZ800.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/MZ1500.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/MZ80A.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/MZ80B.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/MZ2000.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/MZ2200.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/MZ2500.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/X1.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/X1FDC.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/X1CMT.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/RFS.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/TZFS.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/QDDrive.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/MZ-1E05.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/MZ8BFI.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/MZ80AFI.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/MZ80K.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/MZ80FIO.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/T3444M.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/MZ-1E14.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/CMT.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/MZ-1E19.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/MZ-1R12.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/MZ-1R18.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/MZ-1R23.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/MZ-1R37.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/PIO-3034.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/Celestite.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/SASI.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/MZ1E30.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/MZ8BIO3.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/MZ1E24.c
)

set(pZ80_drivers_amstrad_src
	${CMAKE_CURRENT_LIST_DIR}/drivers/Amstrad/PCW9512.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Amstrad/PCW8256.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Amstrad/uPD765.c
)

set(pZ80_drivers_tatung_src
	${CMAKE_CURRENT_LIST_DIR}/drivers/Tatung/EinsteinTC01.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Tatung/EinsteinFDC.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Tatung/WD1770.c
)

# The NABU's drivers. Those in napp/ are the plugins' (.nap): of them the firmware uses what tells the menu that a file is theirs.
set(pZ80_drivers_nabu_src
	${CMAKE_CURRENT_LIST_DIR}/drivers/NABU/NabuPC.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/NABU/NabuHCCA.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/NABU/NabuRomWBW.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/NABU/NabuMenu.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/NABU/NabuNet.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/NABU/NabuMSX.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/NABU/NabuMsx2.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/NABU/NabuMsx2Disk.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/NABU/NabuDisk.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/NABU/NabuConsole.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/NABU/NabuSega.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/NABU/NabuF18A.c
	${CMAKE_CURRENT_LIST_DIR}/../napp/nes/NabuNes.c
	${CMAKE_CURRENT_LIST_DIR}/../napp/pce/NabuPce.c
	${CMAKE_CURRENT_LIST_DIR}/../napp/vectrex/NabuVec.c
	${CMAKE_CURRENT_LIST_DIR}/../napp/galaga/NabuGal.c
	${CMAKE_CURRENT_LIST_DIR}/../napp/agi/NabuAgi.c
	${CMAKE_CURRENT_LIST_DIR}/../napp/sci/NabuSci.c
	${CMAKE_CURRENT_LIST_DIR}/../napp/gb/NabuGb.c
	${CMAKE_CURRENT_LIST_DIR}/../napp/snes/NabuSnes.c
	${CMAKE_CURRENT_LIST_DIR}/../napp/awe/NabuAwe.c
	${CMAKE_CURRENT_LIST_DIR}/../napp/doom/NabuDoom.c
	${CMAKE_CURRENT_LIST_DIR}/../napp/web/NabuWeb.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/NABU/NabuNative.c
	${CMAKE_CURRENT_LIST_DIR}/../napp/video/NabuVideo.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/NABU/NabuText.c
	${CMAKE_CURRENT_LIST_DIR}/../napp/ti99/NabuTi.c
	${CMAKE_CURRENT_LIST_DIR}/../napp/gauntlet/NabuGaunt.c
	${CMAKE_CURRENT_LIST_DIR}/../napp/c64/NabuC64.c
	${CMAKE_CURRENT_LIST_DIR}/../napp/a26/NabuA26.c
	${CMAKE_CURRENT_LIST_DIR}/../napp/pc/NabuXt.c
)

set(pZ80_drivers_other_src
	# Future non-Sharp, non-Amstrad, non-Tatung, non-NABU drivers go here.
)

# OpenZ80 — vanilla/experimenter persona plus the machine-agnostic interface cards it exposes.
# The interface cards are reused verbatim from the Sharp tree (they hold no machine-specific state);
# compiling them into this separate target is independent of the SharpZ80 build.
set(pZ80_drivers_open_src
	${CMAKE_CURRENT_LIST_DIR}/drivers/Other/Open.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/MZ-1R12.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/MZ-1R18.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/MZ-1R23.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/MZ-1R37.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/PIO-3034.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/MZ8BIO3.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/MZ1E24.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/MZ-1E05.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Sharp/Celestite.c
)

# pico6502 (Base6502 model). Mirrors pZ80_common_src above — the support layer (FSPI, ESP, USB
# bridge, PSRAM, cJSON, fault handlers) is CPU-agnostic and shared verbatim; only the CPU core,
# the bus orchestrator and the PIO program differ.
#
# dbgsh.c is shared: the debug shell is CPU-neutral and picks up its 6502 register dump,
# disassembler and assembler from the CPU operations table at the bottom of that file. It compiles
# to nothing unless INCLUDE_DBGSH is defined, which the _DBGSH target variants do.
#
# The core itself is covered by host-side conformance tests — see src/test/M6502.
set(pM6502_common_src
	${CMAKE_CURRENT_LIST_DIR}/M6502.c
	${CMAKE_CURRENT_LIST_DIR}/M6502CPU.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/I8271.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/WD177x.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/MC6854.c
	# The virtual device framework and the chips a 6502 board can carry (the Z80 DMA and the Sharp
	# WD1773 card wrapper stay Z80-only inside devices.c).
	${CMAKE_CURRENT_LIST_DIR}/devices.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Z80CTC.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Z80PIO.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Z80SIO.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/PIT8253.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/PPI8255.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/MC6850.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/I8251.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/MSM5832.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Centronics.c
	${CMAKE_CURRENT_LIST_DIR}/M6502dis.c
	${CMAKE_CURRENT_LIST_DIR}/FSPI.c
	${CMAKE_CURRENT_LIST_DIR}/ESP.c
	${CMAKE_CURRENT_LIST_DIR}/usb_bridge.c
	${CMAKE_CURRENT_LIST_DIR}/usb_descriptor.c
	${CMAKE_CURRENT_LIST_DIR}/psram.c
	${CMAKE_CURRENT_LIST_DIR}/cJSON.c
	${CMAKE_CURRENT_LIST_DIR}/FaultHandlers.c
	${CMAKE_CURRENT_LIST_DIR}/pcprof.c
	${CMAKE_CURRENT_LIST_DIR}/dbgsh.c
)

# pico6809 (Base6809 model). The support layer is shared verbatim, as for the 6502; the CPU core
# (M6809.c, verified against XRoar by src/test/M6809), the bus glue (M6809CPU.c) and the disassembler
# differ. The virtual device framework is the memory-mapped one the 6502 uses, with the chips that are
# not tied to a CPU family. The bus engine is M6809.pio (design doc phase 5), driven by the target bus
# layer M6809CPU_bus.inl, which M6809CPU.c includes.
set(pM6809_common_src
	${CMAKE_CURRENT_LIST_DIR}/M6809.c
	${CMAKE_CURRENT_LIST_DIR}/M6809CPU.c
	${CMAKE_CURRENT_LIST_DIR}/M6809dis.c
	# The WD177x / WD279x chip model and its disc image media: the Dragon's DragonDOS interface and the
	# WD2797 catalogue device an experimenter board places.
	${CMAKE_CURRENT_LIST_DIR}/drivers/WD177x.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/FDImage.c
	${CMAKE_CURRENT_LIST_DIR}/devices.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Z80CTC.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Z80PIO.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Z80SIO.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/PIT8253.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/PPI8255.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/MC6850.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/I8251.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/MSM5832.c
	${CMAKE_CURRENT_LIST_DIR}/drivers/Centronics.c
	${CMAKE_CURRENT_LIST_DIR}/FSPI.c
	${CMAKE_CURRENT_LIST_DIR}/ESP.c
	${CMAKE_CURRENT_LIST_DIR}/usb_bridge.c
	${CMAKE_CURRENT_LIST_DIR}/usb_descriptor.c
	${CMAKE_CURRENT_LIST_DIR}/psram.c
	${CMAKE_CURRENT_LIST_DIR}/cJSON.c
	${CMAKE_CURRENT_LIST_DIR}/FaultHandlers.c
	${CMAKE_CURRENT_LIST_DIR}/pcprof.c
	${CMAKE_CURRENT_LIST_DIR}/dbgsh.c
)

set(bootloader_common_src
	${CMAKE_CURRENT_LIST_DIR}/usb_bridge.c
	${CMAKE_CURRENT_LIST_DIR}/usb_descriptor.c
)

set(pico_common_libs
  pico_stdlib
  pico_multicore
  pico_util
  hardware_dma
  hardware_flash # Needed for flash settings (not currently working)
  hardware_sync  # Needed for flash settings (not currently working)
  hardware_spi
  hardware_pio
  hardware_pwm
  hardware_xip_cache  # Needed for xip_cache_invalidate_all()
  tinyusb_device
  cmsis_core
)

set(pZ80_common_libs
  ${pico_common_libs}
  Zeta
   -Wl,--whole-archive Z80 -Wl,--no-whole-archive
)

set(z80_pio 
  ${CMAKE_CURRENT_LIST_DIR}/z80.pio
)

# The Amstrad PCW's own copy of the bus engine - see the banner in the file.
# Generated for every Z80 target (harmless; only the Amstrad build includes it)
# so the shared variant macro needs no per-model knowledge.
set(z80_amstrad_pio
  ${CMAKE_CURRENT_LIST_DIR}/z80_amstrad.pio
)

set(pM6502_common_libs
  ${pico_common_libs}
)

set(pM6809_common_libs
  ${pico_common_libs}
)

set(pM6502_pio 
  ${CMAKE_CURRENT_LIST_DIR}/M6502.pio
)

set(pM6809_pio
  ${CMAKE_CURRENT_LIST_DIR}/M6809.pio
)

add_subdirectory(model)
add_definitions(-DPARAM_ASSERTIONS_ENABLED_HARDWARE_PIO=1)
