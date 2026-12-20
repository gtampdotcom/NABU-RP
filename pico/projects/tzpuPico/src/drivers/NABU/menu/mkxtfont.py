# Builds the PC emulator's character set (NabuXt.c) as a C array: 256 characters of 8 rows, bit 7 the left.
# Code page 437's places: the menu's own 5x7 font for ASCII (mkmenu.py), the box drawing characters, shades
# and blocks drawn here, and for the accented and Greek letters the nearest plain one. Text mode shows bits 7-2.
import os, re
os.chdir(os.path.dirname(os.path.abspath(__file__)))
src = open('mkmenu.py').read()
F = re.search(r"F = '''(.*?)'''", src, re.S).group(1).split()
assert len(F) == 96
font = [[0] * 8 for _ in range(256)]
for i, s in enumerate(F):
    col = bytes.fromhex(s)
    font[0x20 + i] = [sum(0x40 >> c for c in range(5) if col[c] >> r & 1) for r in range(8)]

def pic(rows):                      # Up to 8 rows of '#' and '.', 6 wide (bits 7-2) or 8.
    out = [sum(0x80 >> c for c, ch in enumerate(r) if ch == '#') for r in rows]
    return (out + [0] * 8)[:8]

SYM = {
    0x01: ['.####.', '#....#', '#.#.##', '#....#', '#.##.#', '#....#', '.####.'],
    0x02: ['.####.', '######', '##.#.#', '######', '##..##', '######', '.####.'],
    0x03: ['.#.#..', '#####.', '#####.', '.###..', '..#...'],
    0x04: ['..#...', '.###..', '#####.', '.###..', '..#...'],
    0x05: ['..#...', '.###..', '#.#.#.', '#####.', '..#...', '.###..'],
    0x06: ['..#...', '.###..', '#####.', '#####.', '..#...', '.###..'],
    0x07: ['', '', '..##..', '.####.', '.####.', '..##..'],
    0x08: ['######', '######', '##..##', '#....#', '#....#', '##..##', '######', '######'],
    0x09: ['', '.####.', '##..##', '#....#', '#....#', '##..##', '.####.'],
    0x0A: ['######', '#....#', '..##..', '.####.', '.####.', '..##..', '#....#', '######'],
    0x0B: ['..###.', '....#.', '.###..', '#...#.', '#...#.', '.###..'],
    0x0C: ['.###..', '#...#.', '#...#.', '.###..', '..#...', '#####.', '..#...'],
    0x0D: ['..###.', '..#.#.', '..###.', '..#...', '.##...', '###...'],
    0x0E: ['.####.', '.#..#.', '.####.', '.#..#.', '.#.##.', '##.##.', '##....'],
    0x0F: ['#.#.#.', '.###..', '##.##.', '.###..', '#.#.#.'],
    0x10: ['#.....', '###...', '#####.', '###...', '#.....'],
    0x11: ['....#.', '..###.', '#####.', '..###.', '....#.'],
    0x12: ['..#...', '.###..', '#.#.#.', '..#...', '#.#.#.', '.###..', '..#...'],
    0x13: ['.#.#..', '.#.#..', '.#.#..', '.#.#..', '', '.#.#..'],
    0x14: ['.####.', '#.#.#.', '#.#.#.', '.##.#.', '..#.#.', '..#.#.', '..#.#.'],
    0x15: ['.###..', '#.....', '.##...', '#..#..', '.##...', '...#..', '.###..'],
    0x16: ['', '', '', '', '#####.', '#####.'],
    0x17: ['..#...', '.###..', '#.#.#.', '..#...', '#.#.#.', '.###..', '..#...', '#####.'],
    0x18: ['..#...', '.###..', '#.#.#.', '..#...', '..#...', '..#...', '..#...'],
    0x19: ['..#...', '..#...', '..#...', '..#...', '#.#.#.', '.###..', '..#...'],
    0x1A: ['', '..#...', '...#..', '#####.', '...#..', '..#...'],
    0x1B: ['', '..#...', '.#....', '#####.', '.#....', '..#...'],
    0x1C: ['', '', '#.....', '#.....', '#####.'],
    0x1D: ['', '.#.#..', '#...#.', '######', '#...#.', '.#.#..'],
    0x1E: ['', '..#...', '.###..', '#####.', '######'],
    0x1F: ['', '######', '#####.', '.###..', '..#...'],
    0x7F: ['', '..#...', '.#.#..', '#...#.', '#...#.', '#####.'],
    0xA9: ['', '', '#####.', '#.....', '#.....'],
    0xAA: ['', '', '#####.', '....#.', '....#.'],
    0xAB: ['#.....', '#..#..', '#.#...', '.#.##.', '#...#.', '...#..', '..###.'],
    0xAC: ['#.....', '#..#..', '#.#...', '.#..#.', '#..##.', '..####', '....#.'],
    0xAE: ['', '..#.#.', '.#.#..', '#.#...', '.#.#..', '..#.#.'],
    0xAF: ['', '#.#...', '.#.#..', '..#.#.', '.#.#..', '#.#...'],
    0xF8: ['.##...', '#..#..', '.##...'],
    0xF9: ['', '', '', '..##..', '..##..'],
    0xFA: ['', '', '', '..#...'],
    0xFE: ['', '', '.###..', '.###..', '.###..'],
}
for c, rows in SYM.items():
    font[c] = pic(rows)

# Letters with accents, Greek, and the like: the plain letter.
LIKE = 'CueaaaaceeeiiiAAEaAooouuyOUcLYPfaiounNao?' + '!'
for i, ch in enumerate(LIKE[:-1]):
    font[0x80 + i] = list(font[ord(ch)])
font[0xAD] = list(font[ord('!')])[::-1][1:] + [0]
for c, ch in zip(range(0xE0, 0xF8), 'aBrnEoutOOOd8oen=+><||/~'):
    font[c] = list(font[ord(ch)])
for c, ch in ((0xFB, 'v'), (0xFC, 'n'), (0xFD, '2')):
    font[c] = list(font[ord(ch)])

# Shades and blocks: whole bytes, so that they meet in 8 dots too.
font[0xB0] = [0x88, 0x22] * 4
font[0xB1] = [0xAA, 0x55] * 4
font[0xB2] = [0x77, 0xDD] * 4
font[0xDB] = [0xFF] * 8
font[0xDC] = [0] * 4 + [0xFF] * 4
font[0xDD] = [0xE0] * 8
font[0xDE] = [0x1C] * 8
font[0xDF] = [0xFF] * 4 + [0] * 4

# Box drawing: up, down, left, right; 1 single, 2 double. Single lines in column 2 and row 3, double in 1 and 3, 2 and 4.
BOX = {0xB3: (1, 1, 0, 0), 0xB4: (1, 1, 1, 0), 0xB5: (1, 1, 2, 0), 0xB6: (2, 2, 1, 0), 0xB7: (0, 2, 1, 0), 0xB8: (0, 1, 2, 0),
       0xB9: (2, 2, 2, 0), 0xBA: (2, 2, 0, 0), 0xBB: (0, 2, 2, 0), 0xBC: (2, 0, 2, 0), 0xBD: (2, 0, 1, 0), 0xBE: (1, 0, 2, 0),
       0xBF: (0, 1, 1, 0), 0xC0: (1, 0, 0, 1), 0xC1: (1, 0, 1, 1), 0xC2: (0, 1, 1, 1), 0xC3: (1, 1, 0, 1), 0xC4: (0, 0, 1, 1),
       0xC5: (1, 1, 1, 1), 0xC6: (1, 1, 0, 2), 0xC7: (2, 2, 0, 1), 0xC8: (2, 0, 0, 2), 0xC9: (0, 2, 0, 2), 0xCA: (2, 0, 2, 2),
       0xCB: (0, 2, 2, 2), 0xCC: (2, 2, 0, 2), 0xCD: (0, 0, 2, 2), 0xCE: (2, 2, 2, 2), 0xCF: (1, 0, 2, 2), 0xD0: (2, 0, 1, 1),
       0xD1: (0, 1, 2, 2), 0xD2: (0, 2, 1, 1), 0xD3: (2, 0, 0, 1), 0xD4: (1, 0, 0, 2), 0xD5: (0, 1, 0, 2), 0xD6: (0, 2, 0, 1),
       0xD7: (2, 2, 1, 1), 0xD8: (1, 1, 2, 2), 0xD9: (1, 0, 1, 0), 0xDA: (0, 1, 0, 1)}
for c, (u, d, l, r) in BOX.items():
    g = [[0] * 8 for _ in range(8)]
    vc = {1: [2], 2: [1, 3]}
    hr = {1: [3], 2: [2, 4]}
    hrow = hr[max(l, r)] if (l or r) else [3]
    vcol = vc[max(u, d)] if (u or d) else [2]
    for x in vc.get(u, []):
        for y in range(0, max(hrow) + 1):
            g[y][x] = 1
    for x in vc.get(d, []):
        for y in range(min(hrow), 8):
            g[y][x] = 1
    for y in hr.get(l, []):
        for x in range(0, max(vcol) + 1):
            g[y][x] = 1
    for y in hr.get(r, []):
        for x in range(min(vcol), 8):
            g[y][x] = 1
    font[c] = [sum(0x80 >> x for x in range(8) if g[y][x]) for y in range(8)]

out = bytes(b for ch in font for b in ch)
assert len(out) == 2048
with open('../../../include/drivers/NABU/NabuXtFont.h', 'w', newline='\n') as o:
    o.write('// Generated by drivers/NABU/menu/mkxtfont.py - do not edit.\n#ifndef NABUXTFONT_H\n#define NABUXTFONT_H\n\n'
            'static const uint8_t xtFont[2048] = {\n')
    for i in range(0, 2048, 16):
        o.write('    ' + ', '.join('0x%02X' % b for b in out[i:i + 16]) + ',\n')
    o.write('};\n\n#endif\n')
print('NabuXtFont.h: 256 characters')
