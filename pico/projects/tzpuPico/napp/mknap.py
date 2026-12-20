# mknap.py - makes a .nap (NabuApp.h) of a native program linked twice: at 0 and at DELTA.
#   mknap.py <image at 0> <image at DELTA> <bss bytes> <entry offset> <name> <out.nap> [psram] [far=...] [<manifest.txt>]
# The manifest: "key=value" lines (version, ext, folder, folderext, name, kind: see NabuApp.h); '#' starts a comment.
# far=<image, far part moved>,<far part>,<far part, image moved>,<far part moved>,<far bss bytes> (moved: by
# DELTA, FAR_DELTA):
# a program in two parts (NAPP_F_FAR, abi 3). The image's links are then with the far part at FAR_BASE.
# The words that differ by DELTA are the relocations; any other difference means code the loader cannot move
# (MOVW/MOVT of an address: build with -mword-relocations), and it stops.
# Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
import struct, sys, zlib

DELTA, FAR_DELTA = 0x100000, 0x100000
a, b = open(sys.argv[1], 'rb').read(), open(sys.argv[2], 'rb').read()
bss, entry, name, out = int(sys.argv[3], 0), int(sys.argv[4], 0), sys.argv[5], sys.argv[6]
flags, manifest, far = 0, b'', None
for arg in sys.argv[7:]:
    if arg == 'psram':
        flags |= 1
    elif arg.startswith('far='):
        f = arg[4:].split(',')
        far = [open(x, 'rb').read() for x in f[:4]] + [int(f[4], 0)]
        flags |= 2
    else:
        lines = []
        for line in open(arg, encoding='utf-8').read().splitlines():
            line = line.split('#', 1)[0].strip()
            if line:
                k, eq, v = line.partition('=')
                if not eq or k.strip() not in ('version', 'ext', 'folder', 'folderext', 'name', 'kind'):
                    sys.exit('mknap: %s: not a manifest line: %s' % (arg, line))
                lines.append('%s=%s' % (k.strip(), ' '.join(v.split())))
        manifest = ('\n'.join(lines) + '\n').encode('latin-1') + b'\0'
        manifest += bytes(-len(manifest) % 4)
        if len(manifest) > 448:
            sys.exit('mknap: the manifest is over 448 bytes')
def pad(x):
    return x + bytes(-len(x) % 4)

# The words of a part (base: its link; moved: the image moved by DELTA; farMoved: the far part moved by FAR_DELTA)
# that are addresses: bit 0 the far part's, bit 1 in the far part.
def words(base, moved, farMoved, inFar):
    if len(base) != len(moved) or (farMoved is not None and len(base) != len(farMoved)):
        sys.exit('mknap: the links differ in size')
    base, moved = pad(base), pad(moved)
    farMoved = pad(farMoved) if farMoved is not None else base
    out, bad = [], []
    for off in range(0, len(base), 4):
        x, y, z = (struct.unpack_from('<I', v, off)[0] for v in (base, moved, farMoved))
        if x == y and x == z:
            continue
        if (y - x) & 0xFFFFFFFF == DELTA and z == x:
            out.append(off | (2 if inFar else 0))
        elif (z - x) & 0xFFFFFFFF == FAR_DELTA and y == x:
            out.append(off | 1 | (2 if inFar else 0))
        else:
            bad.append(off)
    if bad:
        sys.exit('mknap: %d words cannot be relocated, the first at %#x%s (an address in MOVW/MOVT, or a branch '
                 'between the parts?)' % (len(bad), bad[0], ' of the far part' if inFar else ''))
    return out

relocs = words(a, b, far[0] if far else None, False)
farPart = b''
if far:
    relocs += words(far[1], far[2], far[3], True)
    farPart = struct.pack('<II', len(pad(far[1])), far[4]) + pad(far[1])
a = pad(a)
if entry & 1 == 0 or entry >= len(a):
    sys.exit('mknap: napp_main at %#x is not Thumb code in the image' % entry)
table = b''.join(struct.pack('<I', r) for r in relocs)
crc = zlib.crc32(a + table + farPart) & 0xFFFFFFFF
nm = name.encode('latin-1')[:31]
hdr = struct.pack('<IHHIIIIII32s', 0x3150414E, 3 if far else 2, 64 + len(manifest), len(a), bss, entry, len(relocs), flags, crc, nm)
assert len(hdr) == 64
open(out, 'wb').write(hdr + manifest + a + table + farPart)
print('%s: "%s", %d bytes of image, %d of bss, %d relocations%s' % (out, name, len(a), bss, len(relocs),
      ', far part %d + %d bytes (firmware 0.239 on)' % (len(pad(far[1])), far[4]) if far else ''))
