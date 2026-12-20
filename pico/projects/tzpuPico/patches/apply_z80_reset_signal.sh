#!/bin/bash
# apply_z80_reset_signal.sh — Apply the Z80_WITH_RESET_SIGNAL patch to the
# Redcode Z80 emulator library.
#
# This patch adds a compile-time optional reset signal check at every instruction
# boundary inside z80_run.  A pointer+mask pair reads a 32-bit hardware register;
# a non-zero masked result causes z80_run to exit immediately.
#
# Two check points per instruction:
#   1. Pre-instruction boundary (top of while loop) — catches /RESET from previous cycle
#   2. Post-fetch, pre-execute — catches /RESET that arrived during the M1 bus cycle
#
# This matches real Z80 behaviour where /RESET is sampled at M-cycle boundaries.
#
# Tested against Z80 v0.2-pre (2024-04-18) and v0.2-pre (2025-07-02) + master HEAD.
#
# Usage: cd <project_root> && bash projects/tzpuPico/patches/apply_z80_reset_signal.sh

set -e

Z80_DIR="${Z80_DIR:-projects/Z80}"

if [ ! -f "$Z80_DIR/API/Z80.h" ]; then
    echo "ERROR: $Z80_DIR/API/Z80.h not found."
    echo "Set Z80_DIR or run from the project root."
    exit 1
fi

echo "Applying Z80_WITH_RESET_SIGNAL patch to $Z80_DIR ..."

# --- 1. Z80.h: Add reset_signal + reset_signal_mask members ---

if grep -q 'Z80_WITH_RESET_SIGNAL' "$Z80_DIR/API/Z80.h"; then
    echo "  Z80.h: already patched, skipping."
else
    python3 << 'PYEOF'
import sys

with open('Z80_DIR_PLACEHOLDER/API/Z80.h', 'r') as f:
    content = f.read()

insert = '''
#\tifdef Z80_WITH_RESET_SIGNAL
\t\tzuint32 volatile const *reset_signal;
\t\tzuint32 reset_signal_mask;
#\tendif
'''

content = content.replace(
    '\tzuint8 halt_line;\n};',
    '\tzuint8 halt_line;\n' + insert + '};',
    1
)

with open('Z80_DIR_PLACEHOLDER/API/Z80.h', 'w') as f:
    f.write(content)
PYEOF
    sed -i "s|Z80_DIR_PLACEHOLDER|$Z80_DIR|g" /dev/stdin 2>/dev/null || true
    python3 -c "
with open('$Z80_DIR/API/Z80.h', 'r') as f:
    content = f.read()
insert = '''
#\tifdef Z80_WITH_RESET_SIGNAL
\t\tzuint32 volatile const *reset_signal;
\t\tzuint32 reset_signal_mask;
#\tendif
'''
content = content.replace(
    '\tzuint8 halt_line;\n};',
    '\tzuint8 halt_line;\n' + insert + '};',
    1
)
with open('$Z80_DIR/API/Z80.h', 'w') as f:
    f.write(content)
"
    echo "  Z80.h: patched."
fi

# --- 2. Z80.c: Add reset signal checks ---

if grep -q 'Z80_WITH_RESET_SIGNAL' "$Z80_DIR/sources/Z80.c"; then
    echo "  Z80.c: already patched, skipping."
else
    python3 << PYEOF
with open('$Z80_DIR/sources/Z80.c', 'r') as f:
    content = f.read()

# 2a. z80_power: initialise reset_signal
power_old = "\tSP = IX = IY = AF = BC = DE = HL = AF_ = BC_ = DE_ = HL_ =\n\t\tstate ? Z_UINT16(0xFFFF) : 0;\n\t}"
power_new = power_old.replace(
    "\t}",
    "\n#\tifdef Z80_WITH_RESET_SIGNAL\n\t\tself->reset_signal = Z_NULL;\n\t\tself->reset_signal_mask = 0;\n#\tendif\n\t}"
)
content = content.replace(power_old, power_new, 1)

# 2b. Main while loop: pre-instruction boundary check
main_old = "\twhile (self->cycles < self->cycle_limit) /* main execution loop */\n\t\t{\n\t\tif (REQUEST)"
main_new = "\twhile (self->cycles < self->cycle_limit) /* main execution loop */\n\t\t{\n#\t\tifdef Z80_WITH_RESET_SIGNAL\n\t\t\tif (self->reset_signal != Z_NULL && (*self->reset_signal & self->reset_signal_mask))\n\t\t\t\tbreak;\n#\t\tendif\n\n\t\tif (REQUEST)"
content = content.replace(main_old, main_new, 1)

# 2c. Main while loop: post-fetch, pre-execute split
# Find the instruction dispatch line and split it
import re
# Match the final R++; ... insn_table[DATA[0] = FETCH_OPCODE(PC)](self); before the closing }
fetch_pattern = r'(\t\tR\+\+;\n)\t\tself->cycles \+= insn_table\[DATA\[0\] = FETCH_OPCODE\(PC\)\]\(self\);\n\t\t\}'
fetch_replace = r'''\1
#\t\tifdef Z80_WITH_RESET_SIGNAL
\t\t\tDATA[0] = FETCH_OPCODE(PC);
\t\t\tif (self->reset_signal != Z_NULL && (*self->reset_signal & self->reset_signal_mask))
\t\t\t\tbreak;
\t\t\tself->cycles += insn_table[DATA[0]](self);
#\t\telse
\t\t\tself->cycles += insn_table[DATA[0] = FETCH_OPCODE(PC)](self);
#\t\tendif
\t\t}'''
content = re.sub(fetch_pattern, fetch_replace, content, count=1)

# 2d. HALT loop with special reset
halt_sr = '#\tifdef Z80_WITH_SPECIAL_RESET\n\t\telse\t{\n\t\t\tzuint8 opcode;\n\n\t\t\tdo\t{'
halt_sr_new = halt_sr + '\n#\t\t\t\tifdef Z80_WITH_RESET_SIGNAL\n\t\t\t\t\tif (self->reset_signal != Z_NULL && (*self->reset_signal & self->reset_signal_mask))\n\t\t\t\t\t\treturn 0;\n#\t\t\t\tendif\n'
content = content.replace(halt_sr, halt_sr_new, 1)

# 2e. HALT loop without special reset
halt_nsr = '#\telse\n\t\telse do\t{'
halt_nsr_new = halt_nsr + '\n#\t\t\tifdef Z80_WITH_RESET_SIGNAL\n\t\t\t\tif (self->reset_signal != Z_NULL && (*self->reset_signal & self->reset_signal_mask))\n\t\t\t\t\treturn 0;\n#\t\t\tendif\n'
content = content.replace(halt_nsr, halt_nsr_new, 1)

with open('$Z80_DIR/sources/Z80.c', 'w') as f:
    f.write(content)
PYEOF
    echo "  Z80.c: patched."
fi

# --- 3. CMakeLists.txt: Add option and compile definition ---

if grep -q 'WITH_RESET_SIGNAL' "$Z80_DIR/CMakeLists.txt"; then
    echo "  CMakeLists.txt: already patched, skipping."
else
    # Add option after WITH_SPECIAL_RESET block
    sed -i '/option.*WITH_SPECIAL_RESET/,/^NO)/ {
        /^NO)/ a\
\
option($\{PROJECT_NAME\}_WITH_RESET_SIGNAL\
"$\{PROJECT_NAME\}: \\\
Build the implementation of the external reset signal check."\
NO)
    }' "$Z80_DIR/CMakeLists.txt"

    # Add compile definition before WITH_SPECIAL_RESET
    sed -i '/WITH_SPECIAL_RESET.*Z80_WITH_SPECIAL_RESET/ i\
\t$<$<BOOL:${${PROJECT_NAME}_WITH_RESET_SIGNAL}>:Z80_WITH_RESET_SIGNAL>' "$Z80_DIR/CMakeLists.txt"

    echo "  CMakeLists.txt: patched."
fi

echo ""
echo "Done. To enable, add to your CMakeLists.txt:"
echo '  set(Z80_WITH_RESET_SIGNAL YES CACHE BOOL "")'
echo "And add Z80_WITH_RESET_SIGNAL to your app's compile definitions."
