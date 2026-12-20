#!/usr/bin/env python3
# Makes NabuHiGpu.h: the program of the PICO9918's GPU that shows NabuHi.inl's picture from the RAM that
# only the GPU has. It is run after every line.
#
# VRAM   0000 names           0960 this program      0C00 colours of the even lines
#        1570 the last block  1580 sprites, none     1800 patterns of two rows
#        2000 colours of the odd lines               2A00 256 blocks: two addresses, 8 bytes each for them
# GPU    B100 colours, 80 for a line                 hiRows[] patterns, 640 bytes for a row
#
# And NabuBigGpu.h: the same for NabuPic.inl's, if there are too many tiles. Here a row's 32 are 512 bytes,
# of two planes.
# VRAM   0000 names           0400 their palettes    0800 this program      0B00 the last block
#        0F80 sprites, none   1000 patterns of eight rows                   2A00 blocks
# GPU    B100 patterns
import os

ORG, T0, T1, PAT, TAIL, RING, HA, MAX = 0x0960, 0x0C00, 0x2000, 0x1800, 0x1570, 0x2A00, 0xB100, 5
ROWS = [0x8100 + r * 640 for r in range(18)] + [0x4000 + r * 640 for r in range(6)] + [0x7100 + r * 640 for r in range(5)] + [0x6100]

w, labels, fix = [], {}, []
def e(*v): w.extend(x & 0xffff if not isinstance(x, str) else x for x in v)
def op(a):                                      # A register, ('*', r), ('+', r), ('@', address[, r])
    if isinstance(a, int): return 0, a, []
    k = a[0]
    return (1, a[1], []) if k == '*' else (3, a[1], []) if k == '+' else (2, a[2] if len(a) > 2 else 0, [a[1]])
def two(c, s, d):
    ts, s, xs = op(s); td, d, xd = op(d); e(c << 12 | td << 10 | d << 6 | ts << 4 | s, *xs, *xd)
def MOV(s, d): two(0xC, s, d)
def MOVB(s, d): two(0xD, s, d)
def A(s, d): two(0xA, s, d)
def C(s, d): two(8, s, d)
def LI(r, v): e(0x200 | r, v)
def AI(r, v): e(0x220 | r, v)
def ANDI(r, v): e(0x240 | r, v)
def CI(r, v): e(0x280 | r, v)
def SRL(r, n): e(0x900 | n << 4 | r)
def SLA(r, n): e(0xA00 | n << 4 | r)
def one(c, r): e(c | r)
CLR, INC, DEC = 0x4C0, 0x580, 0x600
def J(c, l): fix.append((len(w), c, l)); w.append(0)
JMP, JEQ, JHE, JNE, JL = 0x10, 0x13, 0x14, 0x16, 0x1A
def L(n): labels[n] = len(w)

L('out'); e(0x0340)
MOVB(('@', 0x6000), 0); SRL(0, 8); CI(0, 4); J(JNE, 'out')     # Not our mode: the NABU was reset.
MOVB(('@', 0x7000), 1); SRL(1, 8); CI(1, 240); J(JL, 'd'); e(0x0460, 'up')
L('d')
one(INC, 1); CI(1, 240); J(JL, 'a'); one(CLR, 1)
L('a')                                                         # R1: the next line. Its colours:
MOV(1, 2); ANDI(2, 1); MOVB(('@', 'tab', 2), ('@', 0x6003))
MOV(1, 3); one(INC, 3); CI(3, 240); J(JL, 'b'); one(CLR, 3)
L('b')                                                         # R3: the one after it. Get its colours.
MOV(3, 5); SLA(5, 4); MOV(5, 6); SLA(6, 2); A(6, 5); AI(5, HA)
MOV(3, 7); SRL(7, 3); SLA(7, 4); MOV(7, 6); SLA(6, 2); A(6, 7)
ANDI(3, 1); SLA(3, 1); A(('@', 'base', 3), 7)
for i in range(40): MOV(('+', 5), ('+', 7))
MOV(1, 2); ANDI(2, 7); SLA(2, 4); MOV(2, 6); SLA(6, 2); A(2, 6)  # An eighth of the patterns of the next row.
MOV(1, 7); SRL(7, 3); one(INC, 7); CI(7, 30); J(JL, 'c'); one(CLR, 7)
L('c')
MOV(7, 8); SLA(8, 1); MOV(('@', 'rows', 8), 8); A(6, 8)
ANDI(7, 1); SLA(7, 10); AI(7, PAT); A(6, 7)
for i in range(40): MOV(('+', 8), ('+', 7))
L('up')                                                        # Cells that are new.
LI(9, MAX); MOVB(('@', TAIL), 0); SRL(0, 8)
L('u')
C(0, 10); J(JEQ, 'idle')
MOV(10, 11); SLA(11, 2); MOV(11, 12); SLA(12, 2); A(12, 11); AI(11, RING)
MOV(('+', 11), 12); MOV(('+', 11), 13)
for i in range(4): MOV(('+', 11), ('+', 12))
for i in range(8): MOVB(('+', 11), ('@', i * 80, 13))
one(INC, 10); ANDI(10, 255); one(DEC, 9); J(JNE, 'u')
L('idle'); e(0x0460, 'out')
L('start')
one(CLR, 10); J(JMP, 'idle')
L('tab'); e((T0 >> 6) << 8 | (T1 >> 6))
L('base'); e(T0, T1)
L('rows'); e(*ROWS)
def link(ORG, END):
  for at, c, l in fix:
    d = labels[l] - at - 1
    assert -128 <= d <= 127, (l, d)
    w[at] = c << 8 | d & 0xff
  v = [ORG + labels[x] * 2 if isinstance(x, str) else x for x in w]
  assert ORG + len(v) * 2 <= END
  return [x for y in v for x in (y >> 8, y & 255)]
b = link(ORG, T0)
o = '// Made by menu/mkhigpu.py.\n'
for n, v in (('GPU', ORG), ('START', ORG + labels['start'] * 2), ('TAIL', TAIL), ('RING', RING), ('PAT', PAT), ('ATTR', T0), ('SAT', 0x1580), ('ATTR2', T1), ('COLOUR', HA)):
    o += ('#define HS_' + n).ljust(28) + '0x%04X\n' % v
o += 'static const uint16_t hiRows[30] = { ' + ', '.join('0x%04X' % r for r in ROWS) + ' };\n'
o += 'static const uint8_t hiGpu[] = {\n' + ''.join('    ' + ', '.join('0x%02X' % x for x in b[i:i + 20]) + ',\n' for i in range(0, len(b), 20)) + '};\n'
open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'NabuHiGpu.h'), 'w', newline='\n').write(o)
print(len(b), 'bytes')

BORG, BTAIL, BT, BH = 0x0800, 0x0B00, 0x1000, 0xB100
start = labels['start']
w.clear(); labels.clear(); fix.clear()
L('out'); e(0x0340)
MOVB(('@', 0x6002), 0); J(JNE, 'out')                          # Not our mode: the NABU was reset.
MOVB(('@', 0x7000), 1); SRL(1, 8); CI(1, 240); J(JHE, 'up')
one(INC, 1); CI(1, 240); J(JL, 'a'); one(CLR, 1)
L('a')
MOV(1, 2); ANDI(2, 7)                                          # An eighth of the row after the next.
MOV(1, 3); SRL(3, 3); one(INC, 3); one(INC, 3); CI(3, 30); J(JL, 'b'); AI(3, -30)
L('b')
MOV(3, 5); SLA(5, 9); MOV(2, 6); SLA(6, 6); A(6, 5); AI(5, BH)
ANDI(3, 7); SLA(3, 8); MOV(2, 7); ANDI(7, 3); SLA(7, 6); A(3, 7)
SRL(2, 2); SLA(2, 11); A(2, 7); AI(7, BT)
for i in range(32): MOV(('+', 5), ('+', 7))
L('up')
LI(9, MAX); MOVB(('@', BTAIL), 0); SRL(0, 8)
L('u')
C(0, 10); J(JEQ, 'idle')
MOV(10, 11); SLA(11, 2); MOV(11, 12); SLA(12, 2); A(12, 11); AI(11, RING)
MOV(('+', 11), 12); MOV(('+', 11), 13)
for i in range(4): MOV(('+', 11), ('+', 12))
for i in range(4): MOV(('+', 11), ('+', 13))
one(INC, 10); ANDI(10, 255); one(DEC, 9); J(JNE, 'u')
L('idle'); e(0x0460, 'out')
L('start')
one(CLR, 10); J(JMP, 'idle')
b = link(BORG, 0x0AC0)
o = '// Made by menu/mkhigpu.py.\n'
for n, v in (('GPU', BORG), ('START', BORG + labels['start'] * 2), ('TAIL', BTAIL), ('RING', RING), ('PAT', BT), ('FAR', BH)):
    o += ('#define PB_' + n).ljust(28) + '0x%04X\n' % v
o += 'static const uint8_t bigGpu[] = {\n' + ''.join('    ' + ', '.join('0x%02X' % x for x in b[i:i + 20]) + ',\n' for i in range(0, len(b), 20)) + '};\n'
open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'NabuBigGpu.h'), 'w', newline='\n').write(o)
print(len(b), 'bytes')
