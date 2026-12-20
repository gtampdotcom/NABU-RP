# build.sh - builds a native program for the NABU picoZ80 into a .nap.
#   build.sh <name> "<title>" <file.c>... [-psram]
# A manifest.txt in the first file's folder goes in the header: what it opens as a plugin (NabuApp.h).
# Needs arm-none-eabi-gcc (the Arm GNU Toolchain) and python3 on the PATH. ARMBIN: its bin folder if not.
# Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
set -e
cd "$(dirname "$0")"
[ -n "$ARMBIN" ] && export PATH=$ARMBIN:$PATH
NAME=$1; TITLE=$2; shift 2
SRCS=""; PS=""
for a in "$@"; do if [ "$a" = "-psram" ]; then PS=psram; else SRCS="$SRCS $a"; fi; done
O=build/$NAME
mkdir -p $O
# The first source's folder may have cflags.txt: its flags in place of "-mfloat-abi=soft -Os" (a firmware driver's
# plugin: the firmware's, -O3 with the FPU).
CF=$(dirname $(echo $SRCS | cut -d' ' -f1))/cflags.txt
OPT="-mfloat-abi=soft -Os"
[ -f "$CF" ] && OPT=$(grep -v '^#' "$CF" | tr '\n' ' ')
CC="arm-none-eabi-gcc -mcpu=cortex-m33 -mthumb $OPT -std=gnu11 -Wall -Wextra -Wno-unused-parameter \
    -ffreestanding -fno-common -fno-builtin -mword-relocations -ffunction-sections -fdata-sections -I . -I ../src/drivers/NABU -I ../src/include/drivers/NABU -I ../src/include"
# And sources.txt: more files (patterns, from here) for it.
SF=$(dirname $(echo $SRCS | cut -d' ' -f1))/sources.txt
[ -f "$SF" ] && SRCS="$SRCS $(ls $(grep -v '^#' "$SF"))"
OBJS=""
for s in napp_lib.c $SRCS; do
    o=$O/$(basename ${s%.c}).o
    $CC -c $s -o $o
    OBJS="$OBJS $o"
done
LINK="arm-none-eabi-gcc -mcpu=cortex-m33 -mthumb $OPT -nostdlib -nostartfiles -Wl,--gc-sections -Wl,--no-warn-rwx-segments"
for base in 0 0x100000; do
    $LINK -Wl,--defsym=NAPP_BASE=$base -T napp.ld $OBJS -lgcc -o $O/$NAME.$base.elf
    arm-none-eabi-objcopy -O binary -j .text -j .data $O/$NAME.$base.elf $O/$NAME.$base.bin
done
sym() { arm-none-eabi-nm $1 | awk -v s=$2 '$3 == s { print "0x" $1 }'; }
ENTRY=$(sym $O/$NAME.0.elf napp_main); IEND=$(sym $O/$NAME.0.elf __image_end); BEND=$(sym $O/$NAME.0.elf __bss_end)
MF=$(dirname $(echo $SRCS | cut -d' ' -f1))/manifest.txt
[ -f "$MF" ] || MF=""
# Too big for the SRAM a program has (the firmware's __plugin_end - __plugin_sega, less its 16K stack), and not to
# go all in PSRAM (-psram): in two parts (napp_far.ld), the SRAM part what the firmware has in SRAM.
SRAM=$((0x4F120 - 0x110 - 16384))
if [ -z "$PS" ] && [ $((BEND)) -gt $SRAM ]; then
    for l in "0 0x10000000" "0x100000 0x10000000" "0 0x10100000"; do
        set -- $l
        $LINK -Wl,--defsym=NAPP_BASE=$1 -Wl,--defsym=NAPP_FAR=$2 -T napp_far.ld $OBJS -lgcc -o $O/$NAME.far.$1.$2.elf
        arm-none-eabi-objcopy -O binary -j .text -j .data $O/$NAME.far.$1.$2.elf $O/$NAME.far.$1.$2.bin
        arm-none-eabi-objcopy -O binary -j .far $O/$NAME.far.$1.$2.elf $O/$NAME.far.$1.$2.far
    done
    E=$O/$NAME.far.0.0x10000000.elf
    ENTRY=$(sym $E napp_main); IEND=$(sym $E __image_end); BEND=$(sym $E __bss_end)
    FEND=$(sym $E __far_end); FBEND=$(sym $E __farbss_end)
    [ $((BEND)) -le $SRAM ] || echo "build.sh: its SRAM part ($((BEND)) bytes) is still too big: it goes in PSRAM" >&2
    python3 mknap.py $O/$NAME.far.0.0x10000000.bin $O/$NAME.far.0x100000.0x10000000.bin $((BEND - IEND)) $((ENTRY | 1)) "$TITLE" $O/$NAME.nap \
        far=$O/$NAME.far.0.0x10100000.bin,$O/$NAME.far.0.0x10000000.far,$O/$NAME.far.0x100000.0x10000000.far,$O/$NAME.far.0.0x10100000.far,$((FBEND - FEND)) $MF
else
    python3 mknap.py $O/$NAME.0.bin $O/$NAME.0x100000.bin $((BEND - IEND)) $((ENTRY | 1)) "$TITLE" $O/$NAME.nap $PS $MF
fi
