#!/bin/bash
#
# Generate all persona config file combinations (the Z80 machines, then the pico6502 machines, then
# the pico6809 machines).
# Each config_<P1>_<P2>.json has partition 1 = machine P1, partition 2 = machine P2.
# Both partitions use virtual FDC (the useful default for SD card disk images).
#
# Run from the personas/ directory.
#
# Hand-tuned data lives in tuned/ (the master files) and is pulled in on every run, so a fresh clone
# regenerates exactly the personas that are shipped - edit the masters, never a generated config:
#   tuned/partition/<GUI_NAME>.part   a machine's tuned partition block (drivers, interfaces, memory /
#                                     I/O maps, core). Used for that machine in EVERY Z80 combination in
#                                     place of the default gen_partition block.
#   tuned/persona/config_<P1>_<P2>.json
#                                     a whole persona kept as written (the same-machine pairs carry a
#                                     Virtual FDC partition 1 and a Physical FDC partition 2, the MZ-700
#                                     two tuned cores, Basic and MZ-700 their ESP32 settings). Copied
#                                     verbatim in place of the generated file.
# Every config_*.json is (re)written by this script - the Z80 ones from the table and tuned/, the 6502
# and 6809 ones entirely from the text below.
#

OUTDIR="$(dirname "$0")"

# Machine definitions: GUI_NAME|DRIVER_NAME|FDC_INTERFACE|CPUFREQ|DESCRIPTION
MACHINES=(
    "Basic|||300000000|Vanilla Z80 CPU"
    "MZ-80A|MZ80A|MZ80AFI|300000000|Sharp MZ-80A"
    "MZ-80B|MZ80B|MZ-8BFI|320000000|Sharp MZ-80B"
    "MZ-700|MZ700|MZ-1E05|320000000|Sharp MZ-700"
    "MZ-800|MZ800|MZ-1E05|320000000|Sharp MZ-800"
    "MZ-1500|MZ1500|MZ-1E05|320000000|Sharp MZ-1500"
    "MZ-2000|MZ2000|MZ-8BFI|320000000|Sharp MZ-2000"
    "MZ-2200|MZ2200|MZ-8BFI|320000000|Sharp MZ-2200"
    "MZ-2500|MZ2500|MZ-8BFI|330000000|Sharp MZ-2500"
    "Einstein-TC01|EinsteinTC01|EinsteinFDC|300000000|Tatung Einstein TC-01"
    "NABU-PC|NabuPC|NabuHCCA|300000000|NABU PC"
    "NABU-RomWBW|NabuPC|NabuRomWBW|300000000|NABU PC with RomWBW card"
    "NABU-Menu|NabuPC|NabuMenu|300000000|NABU PC with boot menu"
    "PCW-9512|PCW9512|FDC|330000000|Amstrad PCW-9512"
    "PCW-8256|PCW8256|FDC|330000000|Amstrad PCW-8256/8512"
    "MZ-80K|MZ80K|MZ80FIO|300000000|Sharp MZ-80K"
    "X1|X1|X1FDC|320000000|Sharp X1 / X1 Turbo II"
)
TUNED="${OUTDIR}/tuned"

# A machine's partition block: its tuned master if it has one, else the default below.
# Args: $1=gui_name, then gen_partition's arguments.
emit_partition() {
    local name="$1"; shift
    if [[ -f "${TUNED}/partition/${name}.part" ]]; then
        cat "${TUNED}/partition/${name}.part"
    else
        gen_partition "$@"
    fi
}

# Generate a partition config block for a given machine.
# Args: $1=driver_name $2=fdc_interface $3=cpufreq $4=fdc_type(VIRTUAL|PHYSICAL)
gen_partition() {
    local drv="$1" fdc="$2" freq="$3" fdc_type="$4"

    if [[ -z "$drv" ]]; then
        # Basic CPU — no drivers.
        cat <<PART
                    {
                    "core":   {
                              "voltage":    1.20,
                              "cpufreq":    ${freq},
                              "psramfreq":  133000000
                              },
                    "memory": [   {
                                  "enable":     0,
                                  "addr":       0x0000,
                                  "size":       0x10000,
                                  "type":       "PHYSICAL",
                                  "func":       "",
                                  "tcycwait":   0,
                                  "tcycsync":   0,
                                  "bank":       0,
                                  "task":       "",
                                  "file":       "",
                                  "fileofs":    0
                                  }
                              ],
                    "io":     [   {
                                  "enable":     0,
                                  "addr":       0x0000,
                                  "size":       0x10000,
                                  "type":       "PHYSICAL",
                                  "func":       ""
                                  }
                              ],
                    "drivers":[
                              ]
                    }
PART
    else
        # Machine with driver + FDC interface.
        local param_block=""
        if [[ "$fdc_type" == "VIRTUAL" ]]; then
            param_block='"param":    [ {
                                                                "file":       "",
                                                                "enable":     1
                                                                },
                                                                {
                                                                "file":       "",
                                                                "enable":     1
                                                                }
                                                              ]'
        else
            param_block='"param":    [ ]'
        fi

        cat <<PART
                    {
                    "core":   {
                              "voltage":    1.15,
                              "cpufreq":    ${freq},
                              "psramfreq":  133000000
                              },
                    "memory": [   {
                                  "enable":     0,
                                  "addr":       0x0000,
                                  "size":       0x10000,
                                  "type":       "PHYSICAL",
                                  "func":       "",
                                  "tcycwait":   0,
                                  "tcycsync":   0,
                                  "bank":       0,
                                  "task":       "",
                                  "file":       "",
                                  "fileofs":    0
                                  }
                              ],
                    "io":     [   {
                                  "enable":     0,
                                  "addr":       0x0000,
                                  "size":       0x10000,
                                  "type":       "PHYSICAL",
                                  "func":       ""
                                  }
                              ],
                    "drivers":[   {
                                  "name":       "${drv}",
                                  "enable":     1,
                                  "type":       "VIRTUAL",
                                  "if":         [
                                                  {
                                                  "name":     "${fdc}",
                                                  "type":     "${fdc_type}",
                                                  "enable":   1,
                                                  "rom":      [ ],
                                                  ${param_block}
                                                  }
                                                ]
                                  }
                              ]
                    }
PART
    fi
}

count=0
skipped=0

for m1_entry in "${MACHINES[@]}"; do
    IFS='|' read -r m1_name m1_drv m1_fdc m1_freq m1_desc <<< "$m1_entry"

    for m2_entry in "${MACHINES[@]}"; do
        IFS='|' read -r m2_name m2_drv m2_fdc m2_freq m2_desc <<< "$m2_entry"

        outfile="${OUTDIR}/config_${m1_name}_${m2_name}.json"

        # A hand-tuned persona is copied as kept in tuned/persona.
        if [[ -f "${TUNED}/persona/config_${m1_name}_${m2_name}.json" ]]; then
            cp -f "${TUNED}/persona/config_${m1_name}_${m2_name}.json" "$outfile"
            skipped=$((skipped + 1))
            continue
        fi

        # Generate the config file.
        {
            cat <<HEADER
/* picoZ80 JSON Configuration
   Partition 1: ${m1_desc}
   Partition 2: ${m2_desc}

   Initialisation Order:
   1.  Default: All Physical
   2.  Apply Core Configuration.
   3.  Apply Driver Configuration.
   4.  Apply Memory Configuration.
   5.  Apply IO Configuration.
*/

{
  "rp2350": {
            "core": {
                    "voltage":   1.15,
                    "cpufreq":   240000000,
                    "psramfreq": 133000000
                    },
            "z80": [
                    /* Bootloader Configuration (not used) */
                    {
                    },

                    /* RP2350 Partition 1: ${m1_desc} */
HEADER
            emit_partition "$m1_name" "$m1_drv" "$m1_fdc" "$m1_freq" "VIRTUAL"
            echo ","
            echo ""
            echo "                    /* RP2350 Partition 2: ${m2_desc} */"
            emit_partition "$m2_name" "$m2_drv" "$m2_fdc" "$m2_freq" "VIRTUAL"
            cat <<FOOTER
                   ]
          }
}
FOOTER
        } > "$outfile"

        count=$((count + 1))
    done
done

#=====================================================================================================
# pico6502 personas.
#
# The 6502 configs use the "6502" partition array (index 0 = the unused bootloader slot) and need the
# esp32 block with device "6502", so they are a separate family from the Z80 configs above. Each
# persona needs the firmware variant that carries its driver:
#     Base6502  -> any 6502 firmware (the Open6502 persona is in every build)
#     Open6502  -> the Open6502 firmware (any 6502 build runs it; Open6502 has the deepest device tier)
#     BBC-B     -> the BBC6502 firmware
#     Apple-I   -> the Apple6502 firmware
#
# Unlike the Z80 section these files are ALWAYS regenerated: everything in them comes from this
# script, so editing a 6502 persona means editing it here.
#=====================================================================================================

# GUI_NAME|DESCRIPTION
MACHINES_6502=(
    "Base6502|Vanilla 6502"
    "Open6502|Open / experimenter board"
    "BBC-B|Acorn BBC Model B"
    "BBC-Master|Acorn BBC Master 128"
    "Apple-I|Apple I / replica"
)

# Header paragraph describing a persona (indented to sit inside the file's leading comment).
gen6502_about() {
    case "$1" in
        Base6502) cat <<'TXT'
   Vanilla 6502: a plain 6502 in the socket with nothing virtualised. Everything the host has -
   RAM, ROM, peripherals - stays on the host and every cycle passes through to it. This is the
   persona to bring a new board up with. Runs on any 6502 firmware.
TXT
        ;;
        Open6502) cat <<'TXT'
   Open / experimenter board: a board of your own design - a development board, a single-board
   computer, a breadboard build. No host machine is assumed: describe the board here (the "memory"
   map, the bus tuning keys in the driver object, driver ROMs) and build the peripherals it lacks
   from catalogue chips in "device", wired together in "interlink" (docs/VIRTUAL_6502_DEVICES.md).
   Flash the Open6502 firmware for the deepest device tier (12 devices).
TXT
        ;;
        BBC-B) cat <<'TXT'
   Acorn BBC Model B: physical passthrough with the BBC-B machine DRIVER selected. The driver carries
   the machine knowledge (I/O window, shadow-write window, ROMSEL paging, burst depth - the values
   proven in the 2026-09 speed campaign); any key set in the driver object overrides the driver's
   built-in default. "modelaram": true overlays 16K virtual RAM at $4000-$7FFF for a Model A host,
   "mastermode": true gives it the Master 128 memory model (a MOS 3.x image in "ossocket") with
   the virtual CMOS/RTC in place of the chip the Model B does not have (persisted, clock from the
   ESP32, edited on the web GUI's Master CMOS page); with it, MMFS2 is the Master build of the ROM
   (MMFS2_U_MASTER) in a socket plus the BBC-MMC folder. The full set of virtual interfaces is
   listed in the driver, all off: MMFS card, floppy controller, cassette, Econet, Winchester
   (SCSI/IDE), JIM paged RAM, printer, RS423 and the Teletext adapter - the same cards as the
   Master's, on the same addresses. Needs the BBC6502 firmware.
TXT
        ;;
        BBC-Master) cat <<'TXT'
   Acorn BBC Master 128: the pico in the 65SC12 socket, cputype 65C12 (PHI2 from the host on pin 37,
   1MHz bus held by RDY, CMOS instruction set). The BBC-Master DRIVER is the BBC-B driver in Master-
   HOST mode: ROMSEL/ANDY, the 1770 at $FE24/$FE28 and the MOS 3.x model apply, but LYNNE/HAZEL/ANDY,
   ACCCON, the CMOS and both VIAs are the machine's own. Every sideways bank 0-15 and the MOS are
   sockets the user may override with an image from the SD card; the virtual interfaces (MMFS card,
   floppy controller, cassette, Econet, Winchester SCSI/IDE, JIM paged RAM, printer, RS423, Teletext
   adapter) replace their on-board counterparts when enabled, and "cmos": "virtual" replaces the
   HD146818 and its battery. Needs the BBC6502 firmware.
TXT
        ;;
        Apple-I) cat <<'TXT'
   Apple I / replica: the AppleI machine DRIVER. It declares the Apple I map to the bus engine
   (I/O window $C000-$DFFF for the ACI and PIA, CPU-owned RAM $0000-$7FFF - set "shadowwrhi": 4096
   on a 4K original), loads driver ROMs as virtual ROM (an entry with no "loadaddr" ends at $FFFF:
   a Woz monitor lands at $FF00, an 8K BASIC + monitor image at $E000) and runs the terminal as
   "physical", "virtual" (a virtual PIA on USB serial port "usb") or "mirror" (both at once).
   The "if" entry CMT-ACI is a virtual ACI cassette card (WAV/AIFF/BIN tapes from the SD card,
   W recordings saved back); enable it, with the ACI firmware image as its ROM.
   Needs the Apple6502 firmware (docs/APPLE_I_DRIVER.md).
TXT
        ;;
    esac
}

# One partition block. Args: $1 = GUI name, $2 = partition number.
gen6502_partition() {
    local name="$1" part="$2" desc="$3"
    # CPU type per machine: the Master 128's socket is a 65SC12 (6512 clocking: PHI2 from the host
    # on pin 37, 1MHz bus held by RDY) with the CMOS instruction set MOS 3.x needs - "65C12".
    local cputype="6502" dbeovr="true"
    [[ "$name" == "BBC-Master" ]] && { cputype="65C12"; dbeovr="false"; }
    cat <<PART
                    /* -------------------------------------
                         RP2350 Partition ${part} Configuration - ${desc}
                       ------------------------------------- */
                    {
                    "cputype":     "${cputype}",
                    /* A 6502 host has no DBE pin, so the override is on and we keep the bus.
                       Set false for a 6512, whose host drives DBE. */
                    "dbeoverride": ${dbeovr},
PART
    case "$name" in
        Base6502) cat <<'PART'
                    "core":    {
                               "voltage":    1.30,
                               "cpufreq":    300000000,
                               "psramfreq":  133000000
                               },
                    /* Empty: nothing is virtualised, so the whole address space stays physical and
                       passes through to the host. Add entries here to overlay RAM/ROM from PSRAM. */
                    "memory":  [ ],
                    "drivers": [ {
                                 "enable": 1,
                                 "name":   "Open6502",
                                 "rom":    [ ]
                                 } ],
                    "device":    [ ],
                    "interlink": [ ]
                    }
PART
        ;;
        Open6502) cat <<'PART'
                    "core":    {
                               "voltage":    1.30,
                               "cpufreq":    300000000,
                               "psramfreq":  133000000
                               },
                    /* The board's map: anything not listed passes through to the board. Add
                       entries to overlay RAM/ROM from PSRAM. */
                    "memory":  [ ],
                    /* The generic persona assumes no machine, so the bus engine runs fully
                       conservative until the map is declared here, e.g.
                       "ioregionlo": 49152, "ioregionhi": 57344      (I/O window $C000-$DFFF)
                       "shadowwrlo": 0,     "shadowwrhi": 32768      (CPU-only RAM $0000-$7FFF)
                       Driver ROMs: { "enable": 1, "file": "roms/myboard.rom" } loads the image so
                       it ends at $FFFF; add "loadaddr" to place it elsewhere. */
                    "drivers": [ {
                                 "enable": 1,
                                 "name":   "Open6502",
                                 "rom":    [ ]
                                 } ],
                    /* Catalogue chips (CTC, PIO, 8253, 8255, ACIA, 8251, DART, RTC, printer,
                       MC6854, WD1770, I8271) at memory addresses of your choosing, and the wires
                       between their pins and the CPU's (cpu.IRQ, cpu.NMI ...). */
                    "device":    [ ],
                    "interlink": [ ]
                    }
PART
        ;;
        BBC-B) cat <<'PART'
                    /* 340MHz is the proven Model B clock. VOLTAGE IS PER-BOARD (each unit has its
                       own headroom - the picoZ80 lesson): raise before blaming anything else. */
                    "core":    {
                               "voltage":    1.40,
                               "cpufreq":    340000000,
                               "psramfreq":  133000000
                               },
                    "memory":  [ ],
                    /* The BBC-B DRIVER carries the machine tuning (I/O $FC00-$FEFF, shadow-write
                       $0000-$7FFF, ROMSEL $FE30/$FFF0 -> $8000-$BFFF, burst 3) as built-in
                       defaults. Add keys here to override any of them per machine, e.g.
                       "burstspec": 4, "ioregionhi": 65280. "modelaram": true = Model A host,
                       overlay 16K virtual RAM at $4000-$7FFF. */
                    "drivers": [ {
                                 "enable":    1,
                                 "name":      "BBC-B",
                                 /* PHYSICAL: every RAM cycle on the bus, like a real 6502.
                                    VIRTUAL: the CPU's RAM lives in the pico - only screen memory
                                    is written to the machine (tracked through mode changes) - and
                                    the physical ROMs are captured into virtual sockets at boot
                                    ("romcapture": false keeps them on the bus; a socket entry
                                    { "socket": n, "capture": false } keeps one bank). "speed"
                                    paces VIRTUAL mode: "real" or "max". "timing" sets PHYSICAL
                                    mode: "locked" holds the CPU to the machine's clock (waits are
                                    internal, no extra bus cycles), "free" runs it unpaced. */
                                 "type":      "PHYSICAL",
                                 "speed":     "real",
                                 "timing":    "locked",
                                 "modelaram":  false,
                                 /* Master mode: LYNNE 20K shadow + HAZEL 8K + ANDY 4K, ACCCON
                                    ($FE34) virtualised. Wants a MOS 3.x image in the OS socket;
                                    "fileoffset" picks the OS 16K inside a larger image. */
                                 "mastermode": false,
                                 /* Sideways ROM/RAM sockets 0-15 (ROMSEL banks). An enabled
                                    socket OVERRIDES the physical bank: "ram": true = 16K
                                    sideways RAM, else "file" = 16K ROM image (virtual ROM).
                                    The ROMSEL write still reaches the hardware latch.
                                    e.g. { "socket": 12, "enable": 1, "ram": false,
                                           "file": "roms/bbc/MMFS.rom" }              */
                                 /* OS Socket: a 16K OS ROM virtualised over $C000-$FFFF;
                                    the I/O window $FC00-$FEFF always passes through to the
                                    bus, $C000-$FBFF + the $FF00-$FFFF vectors come from the
                                    image. e.g. { "enable": 1, "file": "roms/bbc/OS12.rom" } */
                                 "ossocket":  { "enable": 0, "file": "" },
                                 "sockets":   [ ],
                                 /* Master mode has its own socket set, so flipping "mastermode"
                                    does not mean re-entering the ROMs: with it on, these replace
                                    "sockets"/"ossocket" once they hold something (a socket, or the
                                    MOS 3.x image enabled in "masterossocket"); left empty, the
                                    Model B set serves both modes. The web GUI shows the set that
                                    matches the Master mode tick and saves both. */
                                 "masterossocket": { "enable": 0, "file": "" },
                                 "mastersockets":  [ ],
                                 "rom":       [ ],
                                 /* The virtual interfaces, each overriding its hardware counterpart
                                    at the same addresses when enabled - all off here; enable what
                                    the machine lacks (web GUI: Drivers > Interfaces). BBC-MMC: a
                                    directory of .ssd/.dsd images on the pico's SD card presented as
                                    a FAT32 card to an MMFS/MMFS2 ROM on the User VIA (a BEEB.MMB in
                                    it serves MMFS too). BBC-FDC: a virtual floppy controller serving
                                    images (a slot of "ram:<size>" is a RAM disc). CMT-UEF: a virtual
                                    cassette (UEF). BBC-NET: Econet over AUN/WiFi (bridge or
                                    fileserver; station from the $FE18 links, or CMOS in Master
                                    mode). BBC-SCSI: the Acorn SCSI host adapter at $FC40 (ADFS 1.30)
                                    or, "chip": "ide", an 8-bit IDE/CF board (ADFS 1.33/1.53) -
                                    Winchester images as drives :0-:3. BBC-JIMRAM: paged RAM in JIM
                                    ($FD00, page registers $FCFD/$FCFE, Pi1MHz convention). BBC-PRN:
                                    the parallel printer on the User VIA, spooled to the SD card or a
                                    network printer. BBC-RS423: the serial port on the pico's third
                                    USB serial port or TCP. BBC-TTX: the Acorn Teletext adapter at
                                    $FC10 fed from .t42 captures or a packet server. */
                                 "if":        [ {
                                                "name":   "BBC-MMC",
                                                "type":   "VIRTUAL",
                                                "enable": 0,
                                                "rom":    [ ],
                                                "param":  [ { "enable": 1, "file": "mmfs" } ]
                                                },
                                                {
                                                /* No "chip"/"board": the firmware picks the Model B's 8271 at
                                                   $FE80, or the Master's 1770 at $FE24/$FE28 in Master mode.
                                                   "chip": "1770" + "board": "acorn" is the Model B 1770 board. */
                                                "name":   "BBC-FDC",
                                                "type":   "VIRTUAL",
                                                "enable": 0,
                                                "rom":    [ ],
                                                "param":  [ { "enable": 1, "file": "" }, { "enable": 1, "file": "" },
                                                            { "enable": 1, "file": "" }, { "enable": 1, "file": "" } ]
                                                },
                                                {
                                                "name":   "CMT-UEF",
                                                "type":   "VIRTUAL",
                                                "enable": 0,
                                                "speed":  1,
                                                "rom":    [ ],
                                                "param":  [ ]
                                                },
                                                {
                                                "name":   "BBC-NET",
                                                "type":   "VIRTUAL",
                                                "enable": 0,
                                                "station": 0,
                                                "net":     0,
                                                "server":  "",
                                                "serverstation": 254,
                                                "aunport": 32768,
                                                "rom":    [ ],
                                                "param":  [ ]
                                                },
                                                {
                                                "name":   "BBC-SCSI",
                                                "type":   "VIRTUAL",
                                                "enable": 0,
                                                "chip":   "scsi",
                                                "cache":  128,
                                                "rom":    [ ],
                                                "param":  [ { "enable": 1, "file": "", "readonly": 0 }, { "enable": 0, "file": "", "readonly": 0 },
                                                            { "enable": 0, "file": "", "readonly": 0 }, { "enable": 0, "file": "", "readonly": 0 } ]
                                                },
                                                {
                                                "name":   "BBC-JIMRAM",
                                                "type":   "VIRTUAL",
                                                "enable": 0,
                                                "size":   512,
                                                "bytemode": 0,
                                                "rom":    [ ],
                                                "param":  [ { "enable": 1, "file": "" } ]
                                                },
                                                {
                                                "name":   "BBC-PRN",
                                                "type":   "VIRTUAL",
                                                "enable": 0,
                                                "idle":   3,
                                                "splitff": 0,
                                                "forward": "",
                                                "rom":    [ ],
                                                "param":  [ { "enable": 1, "file": "prn/BBC" } ]
                                                },
                                                {
                                                "name":   "BBC-RS423",
                                                "type":   "VIRTUAL",
                                                "enable": 0,
                                                "pace":   1,
                                                "rom":    [ ],
                                                "param":  [ { "enable": 1, "file": "usb" } ]
                                                },
                                                {
                                                "name":   "BBC-TTX",
                                                "type":   "VIRTUAL",
                                                "enable": 0,
                                                "rom":    [ ],
                                                "param":  [ { "enable": 1, "file": "" }, { "enable": 1, "file": "" },
                                                            { "enable": 1, "file": "" }, { "enable": 1, "file": "" } ]
                                                } ]
                                 } ],
                    "device":    [ ],
                    "interlink": [ ]
                    }
PART
        ;;
        BBC-Master) cat <<'PART'
                    /* 330MHz is the proven Master 128 clock (6512-type host). VOLTAGE IS PER-BOARD (each unit has its
                       own headroom - the picoZ80 lesson): raise before blaming anything else. */
                    "core":    {
                               "voltage":    1.40,
                               "cpufreq":    330000000,
                               "psramfreq":  133000000
                               },
                    "memory":  [ ],
                    /* The BBC-B DRIVER carries the machine tuning (I/O $FC00-$FEFF, shadow-write
                       $0000-$7FFF, ROMSEL $FE30/$FFF0 -> $8000-$BFFF, burst 3) as built-in
                       defaults. Add keys here to override any of them per machine, e.g.
                       "burstspec": 4, "ioregionhi": 65280. "modelaram": true = Model A host,
                       overlay 16K virtual RAM at $4000-$7FFF. */
                    "drivers": [ {
                                 "enable":    1,
                                 "name":      "BBC-Master",
                                 /* PHYSICAL: every RAM cycle on the bus, like a real 6502.
                                    VIRTUAL: the CPU's RAM lives in the pico - only screen memory
                                    is written to the machine (tracked through mode changes) - and
                                    the physical ROMs are captured into virtual sockets at boot
                                    ("romcapture": false keeps them on the bus; a socket entry
                                    { "socket": n, "capture": false } keeps one bank). "speed"
                                    paces VIRTUAL mode: "real" or "max". "timing" sets PHYSICAL
                                    mode: "locked" holds the CPU to the machine's clock (waits are
                                    internal, no extra bus cycles), "free" runs it unpaced. */
                                 "type":      "PHYSICAL",
                                 "speed":     "real",
                                 "timing":    "locked",
                                 "modelaram":  false,
                                 /* Master mode: LYNNE 20K shadow + HAZEL 8K + ANDY 4K, ACCCON
                                    ($FE34) virtualised. Wants a MOS 3.x image in the OS socket;
                                    "fileoffset" picks the OS 16K inside a larger image. */
                                 "mastermode": false,
                                 /* CMOS/RTC: "host" = the Master's own HD146818 (and battery);
                                    "virtual" = the pico's tap in its place - *CONFIGURE persisted
                                    (see "persist"), the clock from the ESP32 (browser/SNTP), the
                                    web GUI's Master CMOS page to edit it. On the first boot without
                                    a saved image the chip's own settings are copied as the MOS
                                    reads them. */
                                 "cmos":       "host",
                                 /* Sideways ROM/RAM sockets 0-15 (ROMSEL banks). An enabled
                                    socket OVERRIDES the physical bank: "ram": true = 16K
                                    sideways RAM, else "file" = 16K ROM image (virtual ROM).
                                    The ROMSEL write still reaches the hardware latch.
                                    e.g. { "socket": 12, "enable": 1, "ram": false,
                                           "file": "roms/bbc/MMFS.rom" }              */
                                 /* OS Socket: a 16K OS ROM virtualised over $C000-$FFFF;
                                    the I/O window $FC00-$FEFF always passes through to the
                                    bus, $C000-$FBFF + the $FF00-$FFFF vectors come from the
                                    image. e.g. { "enable": 1, "file": "roms/bbc/OS12.rom" } */
                                 "ossocket":  { "enable": 0, "file": "" },
                                 "sockets":   [ ],
                                 "rom":       [ ],
                                 /* The virtual interfaces, each overriding its hardware counterpart
                                    at the same addresses when enabled - all off here; enable what
                                    the machine lacks (web GUI: Drivers > Interfaces). BBC-MMC: a
                                    directory of .ssd/.dsd images on the pico's SD card presented as
                                    a FAT32 card to the Master's MMFS2 ROM (a BEEB.MMB in it serves
                                    MMFS too). BBC-FDC: the on-board 1770 replaced by a virtual one
                                    serving images (a slot of "ram:<size>" is a RAM disc). CMT-UEF: a
                                    virtual cassette (UEF). BBC-NET: Econet over AUN/WiFi (bridge or
                                    fileserver; the station is CMOS byte 0). BBC-SCSI: the Acorn SCSI
                                    host adapter at $FC40 (ADFS 1.50) or, "chip": "ide", an 8-bit
                                    IDE/CF board (ADFS 1.53) - Winchester images as drives :0-:3.
                                    BBC-JIMRAM: paged RAM in JIM ($FD00, page registers $FCFD/$FCFE,
                                    Pi1MHz convention). BBC-PRN: the parallel printer on the User
                                    VIA, spooled to the SD card or a network printer. BBC-RS423: the
                                    serial port on the pico's third USB serial port or TCP. BBC-TTX:
                                    the Acorn Teletext adapter at $FC10 fed from .t42 captures or a
                                    packet server. */
                                 "if":        [ {
                                                "name":   "BBC-MMC",
                                                "type":   "VIRTUAL",
                                                "enable": 0,
                                                "rom":    [ ],
                                                "param":  [ { "enable": 1, "file": "mmfs" } ]
                                                },
                                                {
                                                "name":   "BBC-FDC",
                                                "type":   "VIRTUAL",
                                                "enable": 0,
                                                "chip":   "1770",
                                                "board":  "master",
                                                "rom":    [ ],
                                                "param":  [ { "enable": 1, "file": "" }, { "enable": 1, "file": "" },
                                                            { "enable": 1, "file": "" }, { "enable": 1, "file": "" } ]
                                                },
                                                {
                                                "name":   "CMT-UEF",
                                                "type":   "VIRTUAL",
                                                "enable": 0,
                                                "speed":  1,
                                                "rom":    [ ],
                                                "param":  [ ]
                                                },
                                                {
                                                "name":   "BBC-NET",
                                                "type":   "VIRTUAL",
                                                "enable": 0,
                                                "station": 0,
                                                "net":     0,
                                                "server":  "",
                                                "serverstation": 254,
                                                "aunport": 32768,
                                                "rom":    [ ],
                                                "param":  [ ]
                                                },
                                                {
                                                "name":   "BBC-SCSI",
                                                "type":   "VIRTUAL",
                                                "enable": 0,
                                                "chip":   "scsi",
                                                "cache":  128,
                                                "rom":    [ ],
                                                "param":  [ { "enable": 1, "file": "", "readonly": 0 }, { "enable": 0, "file": "", "readonly": 0 },
                                                            { "enable": 0, "file": "", "readonly": 0 }, { "enable": 0, "file": "", "readonly": 0 } ]
                                                },
                                                {
                                                "name":   "BBC-JIMRAM",
                                                "type":   "VIRTUAL",
                                                "enable": 0,
                                                "size":   512,
                                                "bytemode": 0,
                                                "rom":    [ ],
                                                "param":  [ { "enable": 1, "file": "" } ]
                                                },
                                                {
                                                "name":   "BBC-PRN",
                                                "type":   "VIRTUAL",
                                                "enable": 0,
                                                "idle":   3,
                                                "splitff": 0,
                                                "forward": "",
                                                "rom":    [ ],
                                                "param":  [ { "enable": 1, "file": "prn/BBC" } ]
                                                },
                                                {
                                                "name":   "BBC-RS423",
                                                "type":   "VIRTUAL",
                                                "enable": 0,
                                                "pace":   1,
                                                "rom":    [ ],
                                                "param":  [ { "enable": 1, "file": "usb" } ]
                                                },
                                                {
                                                "name":   "BBC-TTX",
                                                "type":   "VIRTUAL",
                                                "enable": 0,
                                                "rom":    [ ],
                                                "param":  [ { "enable": 1, "file": "" }, { "enable": 1, "file": "" },
                                                            { "enable": 1, "file": "" }, { "enable": 1, "file": "" } ]
                                                } ]
                                 } ],
                    "device":    [ ],
                    "interlink": [ ]
                    }
PART
        ;;
        Apple-I) cat <<'PART'
                    "core":    {
                               "voltage":    1.30,
                               "cpufreq":    300000000,
                               "psramfreq":  133000000
                               },
                    "memory":  [ ],
                    /* The AppleI DRIVER carries the machine tuning (I/O $C000-$DFFF, shadow-write
                       $0000-$7FFF) as built-in defaults; add keys to override, e.g.
                       "shadowwrhi": 4096 on a 4K original.
                       "terminal": "physical" (the machine's keyboard + display), "virtual" (a
                       virtual PIA bridged to USB serial port "usb", 2-4) or "mirror" (both).
                       Driver ROMs, e.g. { "enable": 1, "file": "roms/apple1/wozmon.rom" }: with no
                       "loadaddr" the image ends at $FFFF.
                       "if": CMT-ACI = a virtual ACI cassette card at $C000-$C0FF. "rom" = its
                       PROM, the 256-byte ACI firmware, placed at $C100 (disable the entry to use
                       a real ACI card's PROM instead). "param" = up to 6 tapes
                       (.wav / .aif recordings or raw binaries, e.g. cmt/apple1/BASIC.wav);
                       "leader" = minimum leader in seconds. Enable it only with no real ACI
                       card's cassette in use - the virtual card answers $C000-$C0FF. */
                    "drivers": [ {
                                 "enable":   1,
                                 "name":     "AppleI",
                                 "terminal": "physical",
                                 "usb":      2,
                                 "rom":      [ ],
                                 "if":       [ {
                                               "name":   "CMT-ACI",
                                               "type":   "VIRTUAL",
                                               "enable": 0,
                                               "leader": 1.0,
                                               "rom":    [ { "enable": 1, "file": "roms/apple1/wozaci.rom" } ],
                                               "param":  [ ]
                                               } ]
                                 } ],
                    "device":    [ ],
                    "interlink": [ ]
                    }
PART
        ;;
    esac
}

count6502=0
for m1_entry in "${MACHINES_6502[@]}"; do
    IFS='|' read -r m1_name m1_desc <<< "$m1_entry"
    for m2_entry in "${MACHINES_6502[@]}"; do
        IFS='|' read -r m2_name m2_desc <<< "$m2_entry"
        outfile="${OUTDIR}/config_${m1_name}_${m2_name}.json"

        # The global core block follows the more demanding partition (the BBC runs at 340MHz).
        if [[ "$m1_name" == "BBC-B" || "$m2_name" == "BBC-B" || "$m1_name" == "BBC-Master" || "$m2_name" == "BBC-Master" ]]; then
            gvolt="1.40"; gfreq="340000000"
        else
            gvolt="1.30"; gfreq="300000000"
        fi

        {
            echo "/* pico6502 JSON Configuration"
            echo "   Partition 1: ${m1_desc}"
            echo "   Partition 2: ${m2_desc}"
            echo ""
            gen6502_about "$m1_name"
            if [[ "$m2_name" != "$m1_name" ]]; then
                echo ""
                gen6502_about "$m2_name"
            fi
            cat <<HEADER

   Initialisation Order:
   1.  Default: All Physical
   2.  Apply Core Configuration.
   3.  Apply Driver Configuration.
   3a. Apply default Driver Configuration.
   3b. Apply Interface Configuration.
   4.  Apply Memory Configuration.
   5.  Apply Device Configuration.

   NB: a 6502 has no I/O address space - its peripherals are memory mapped - so unlike the Z80
   personas there is no "io" array. The "6502" array is indexed by flash partition exactly as the
   Z80's "z80" array is; index 0 is the unused bootloader slot.

   Generated by esp32/personas/generate_combos.sh - edit the script, not this file.
*/
{
  /* -------------------------------------------
      RP2350 Configuration Block
     ------------------------------------------- */
  "rp2350": {
            "core": {
                    "voltage":   ${gvolt},
                    "cpufreq":   ${gfreq},
                    "psramfreq": 133000000
                    },
            "6502": [
                    /* -------------------------------------
                         Bootloader Configuration
                       ------------------------------------- */
                    /* Currently not used. */
                    {
                    },

HEADER
            gen6502_partition "$m1_name" 1 "$m1_desc"
            echo "                    ,"
            echo ""
            gen6502_partition "$m2_name" 2 "$m2_desc"
            cat <<'FOOTER'
                    ]
           },

  /* -------------------------------------------
      ESP32 Configuration Block
     ------------------------------------------- */
  /* Not optional: the firmware detaches this object before parsing the rp2350 half. "device" must
     be one of Z80 / 6502 / 6512 - the ESP32 drives DBE_OVR from it, so it has to agree with the
     cputype above. */
  "esp32":  {
            "core": {
                    "device":   "6502",
                    "mode":     0
                    },
            "wifi": {
                    "ssid":     "p6502",
                    "password": "p6502p6502",
                    "ip":       "192.168.4.4",
                    "netmask":  "255.255.255.0",
                    "gateway":  "192.168.4.1",
                    "wifimode": "ap",
                    "dhcp":     1,
                    "override": 1,
                    "webfs":    "webfs",
                    "persist":  0
                    }
           }
}
FOOTER
        } > "$outfile"
        count6502=$((count6502 + 1))
    done
done

#=====================================================================================================
# pico6809 personas.
#
# The "6809" partition array (index 0 = the unused bootloader slot) and device "6809" in the esp32 block.
#     Base6809  -> any 6809 firmware (the Open6809 persona is in every build)
#     Dragon-32 -> the Dragon6809 firmware (drivers/Dragon/Dragon.c)
#     Dragon-64 -> the Dragon6809 firmware
# ALWAYS regenerated, as the 6502 family: edit the persona here, not in the generated files.
#=====================================================================================================

# GUI_NAME|DESCRIPTION
MACHINES_6809=(
    "Base6809|Vanilla 6809"
    "Dragon-32|Dragon Data Dragon 32"
    "Dragon-64|Dragon Data Dragon 64"
)

gen6809_about() {
    case "$1" in
        Base6809) cat <<'TXT'
   Vanilla 6809: an MC6809E in the socket (cputype "6309e" for an HD63C09E) with nothing virtualised -
   the Open6809 persona with an empty memory map, every cycle passes through to the host. The persona
   to bring a new 6809E host up with. Runs on any 6809 firmware.
TXT
        ;;
        Dragon-32) cat <<'TXT'
   Dragon 32: the Dragon32 machine DRIVER (drivers/Dragon/Dragon.c). PHYSICAL: the Dragon's own RAM,
   ROM and I/O, every cycle on its bus. VIRTUAL: RAM and BASIC (rom[0]) from the pico, only the I/O
   page ($FF00-$FFDF) and the video RAM writes reach the Dragon - the driver follows the SAM (display
   base and mode, written over the bus) to keep the displayed RAM in the Dragon ("video": "track"; or
   "all" / "none"). Virtual interfaces, off here: DRAGONCART - a cartridge slot (the DragonDOS ROM at
   $C000, changeable from the web GUI), DRAGONFDC - the DragonDOS floppy controller (the WD2797 and
   drive latch at $FF40, four .vdk / .dsk images on the SD card), CMT-CAS - a cassette deck playing
   .cas files from the SD card and recording CSAVE. Together the first two are a DragonDOS cartridge.
   Needs the Dragon6809 firmware.
TXT
        ;;
        Dragon-64) cat <<'TXT'
   Dragon 64: the Dragon64 machine DRIVER - the Dragon 32 driver plus the 64K machine: in VIRTUAL mode
   rom[0] is the 32K-mode BASIC and rom[1] the 64K-mode BASIC (PIA1 PB2 selects, as on the board), the
   SAM's map type 1 gives 64K of RAM, and in either mode a virtual DragonDOS ROM steps aside while the
   machine is in 64K mode. The 6551 ACIA at $FF04 stays the Dragon's own. Same virtual interfaces as the
   Dragon 32. Needs the Dragon6809 firmware.
TXT
        ;;
    esac
}

# One partition block. Args: $1 = GUI name, $2 = partition number, $3 = description.
gen6809_partition() {
    local name="$1" part="$2" desc="$3"
    cat <<PART
                    /* -------------------------------------
                         RP2350 Partition ${part} Configuration - ${desc}
                       ------------------------------------- */
                    {
                    /* 6809e (MC6809E, E/Q from the host), 6309e (HD63C09E); 6809 / 6309 = crystal parts. */
                    "cputype": "6809e",
PART
    # Read shadow: "verify" on the Dragon personas (the SAM rules it follows are theirs), "off" elsewhere.
    case "$name" in
        Dragon-32|Dragon-64) cat <<'PART'
                    /* Read shadow (physical mode, ~99% of real speed instead of ~68%): "on", "off", or "verify" - serve from the copy and count any stale byte (dbgsh shows the count; keep it at 0 before switching to "on"). */
                    "shadow":  "verify",
PART
        ;;
        *) cat <<'PART'
                    /* Read shadow: "off" - its coherency rules are the Dragon/CoCo SAM host's (M6809CPU_shadow.inl). */
                    "shadow":  "off",
PART
        ;;
    esac
    cat <<PART
                    /* 300MHz: the bus engine's E-window placement is measured at 250-340MHz (sim/pio6809). */
                    "core":    {
                               "voltage":    1.30,
                               "cpufreq":    300000000,
                               "psramfreq":  133000000
                               },
                    "memory":  [ ],
PART
    case "$name" in
        Base6809) cat <<'PART'
                    "drivers": [ {
                                 "enable":    1,
                                 "name":      "Open6809",
                                 "type":      "PHYSICAL",
                                 "rom":       [ ]
                                 } ],
                    "device":    [ ],
                    "interlink": [ ]
                    }
PART
        ;;
        Dragon-32|Dragon-64)
            local drv="Dragon32" roms='{ "enable": 1, "file": "roms/dragon/d32.rom" }'
            if [[ "$name" == "Dragon-64" ]]; then
                drv="Dragon64"
                roms='{ "enable": 1, "file": "roms/dragon/d64rom1.rom" },
                                              { "enable": 1, "file": "roms/dragon/d64rom2.rom" }'
            fi
            cat <<PART
                    "drivers": [ {
                                 "enable":    1,
                                 "name":      "${drv}",
                                 /* PHYSICAL: every cycle on the Dragon's bus. VIRTUAL: RAM and ROM in the pico. */
                                 "type":      "PHYSICAL",
                                 /* Virtual mode: which RAM is sent to the Dragon's video - "track" (what the
                                    SAM displays, copied once when first displayed), "all", "none". */
                                 "video":     "track",
                                 /* BASIC for virtual mode (a physical Dragon uses its own). */
                                 "rom":       [ ${roms} ],
                                 "if":        [ {
                                                /* Cartridge slot: the ROM below at \$C000 (8K, mirrored to \$FEFF) - a
                                                   DragonDOS ROM, or any ROM cartridge. Changed or taken out from the
                                                   web GUI Cartridge menu (the Dragon cold-starts); empty = the
                                                   Dragon's own cartridge port answers. */
                                                "name":   "DRAGONCART",
                                                "type":   "VIRTUAL",
                                                "enable": 0,
                                                "rom":    [ { "enable": 1, "file": "roms/dragon/ddos12a.rom" } ]
                                                },
                                                {
                                                /* Floppy controller: the WD2797 + drive latch at \$FF40-\$FF5F, drives
                                                   1-4 = the param files (.vdk or .dsk/JVC on the SD card; "readonly":
                                                   1 protects one), changed from the web GUI Floppy menu. While it is
                                                   on, a real disc cartridge's controller is not seen. "speed": 1 =
                                                   real disc timing. */
                                                "name":   "DRAGONFDC",
                                                "type":   "VIRTUAL",
                                                "enable": 0,
                                                "speed":  1,
                                                "rom":    [],
                                                "param":  [ { "enable": 1, "file": "" }, { "enable": 1, "file": "" },
                                                            { "enable": 1, "file": "" }, { "enable": 1, "file": "" } ]
                                                },
                                                {
                                                /* Cassette: the param files play in order (CLOAD / CLOADM), CSAVE is
                                                   recorded into "record". "pad": ms of leader played at each motor-on. */
                                                "name":   "CMT-CAS",
                                                "type":   "VIRTUAL",
                                                "enable": 0,
                                                "pad":    500,
                                                "record": "",
                                                "rom":    [ ],
                                                "param":  [ ]
                                                } ]
                                 } ],
                    "device":    [ ],
                    "interlink": [ ]
                    }
PART
        ;;
    esac
}

count6809=0
for m1_entry in "${MACHINES_6809[@]}"; do
    IFS='|' read -r m1_name m1_desc <<< "$m1_entry"
    for m2_entry in "${MACHINES_6809[@]}"; do
        IFS='|' read -r m2_name m2_desc <<< "$m2_entry"
        outfile="${OUTDIR}/config_${m1_name}_${m2_name}.json"
        {
            echo "/* pico6809 JSON Configuration"
            echo "   Partition 1: ${m1_desc}"
            echo "   Partition 2: ${m2_desc}"
            echo ""
            gen6809_about "$m1_name"
            if [[ "$m2_name" != "$m1_name" ]]; then
                echo ""
                gen6809_about "$m2_name"
            fi
            cat <<'HEADER'

   NB: the 6809's peripherals are memory mapped, so there is no "io" array. The "6809" array is indexed
   by flash partition; index 0 is the unused bootloader slot.

   Generated by esp32/personas/generate_combos.sh - edit the script, not this file.
*/
{
  "rp2350": {
            "core": {
                    "voltage":   1.30,
                    "cpufreq":   300000000,
                    "psramfreq": 133000000
                    },
            "6809": [
                    /* Bootloader Configuration - not used. */
                    {
                    },

HEADER
            gen6809_partition "$m1_name" 1 "$m1_desc"
            echo "                    ,"
            echo ""
            gen6809_partition "$m2_name" 2 "$m2_desc"
            cat <<'FOOTER'
                    ]
           },
  /* "device" is 6809 or 6309 (the web GUI's processor family). */
  "esp32":  {
            "core": {
                    "device":   "6809",
                    "mode":     0
                    },
            "wifi": {
                    "ssid":     "p6809",
                    "password": "p6809p6809",
                    "ip":       "192.168.4.4",
                    "netmask":  "255.255.255.0",
                    "gateway":  "192.168.4.1",
                    "wifimode": "ap",
                    "dhcp":     1,
                    "override": 1,
                    "webfs":    "webfs",
                    "persist":  0
                    }
           }
}
FOOTER
        } > "$outfile"
        count6809=$((count6809 + 1))
    done
done

echo "Generated ${count} Z80 config files and copied ${skipped} hand-tuned masters (tuned/persona); (re)generated ${count6502} 6502 and ${count6809} 6809 config files."
