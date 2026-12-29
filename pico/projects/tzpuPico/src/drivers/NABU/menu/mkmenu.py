# Builds the boot menu ROM and writes it as a C array, with the glyphs it gets from the driver. Needs sjasmplus.
# 5x7 font: five column bytes (bit 0 = top) per character from 0x20.
import os, subprocess
os.chdir(os.path.dirname(os.path.abspath(__file__)))
F = '''0000000000 00005F0000 0007000700 147F147F14 242A7F2A12 2313086462 3649562050 0005030000
001C224100 0041221C00 2A1C7F1C2A 08083E0808 0050300000 0808080808 0060600000 2010080402
3E5149453E 00427F4000 4261514946 2141454B31 1814127F10 2745454539 3C4A494930 0171090503
3649494936 064949291E 0036360000 0056360000 0814224100 1414141414 0041221408 0201510906
324979413E 7E1111117E 7F49494936 3E41414122 7F4141221C 7F49494941 7F09090901 3E4149497A
7F0808087F 00417F4100 2040413F01 7F08142241 7F40404040 7F020C027F 7F0408107F 3E4141413E
7F09090906 3E4151215E 7F09192946 4649494931 01017F0101 3F4040403F 1F2040201F 3F4038403F
6314081463 0708700807 6151494543 007F414100 0204081020 0041417F00 0402010204 4040404040
0001020400 2054545478 7F48444438 3844444420 384444487F 3854545418 087E090102 0C5252523E
7F08040478 00447D4000 2040443D00 7F10284400 00417F4000 7C04180478 7C08040478 3844444438
7C14141408 081414187C 7C08040408 4854545420 043F444020 3C4040207C 1C2040201C 3C4030403C
4428102844 0C5050503C 4464544C44 0008364100 00007F0000 0041360800 0804081008 0000000000'''.split()
assert len(F) == 96
FONT = []
for s in F:
    col = bytes.fromhex(s)
    FONT += [sum(0x40 >> c for c in range(5) if col[c] >> r & 1) for r in range(8)]
# Icons: two characters (12x8, text mode shows 6 bits of each byte), icon i in characters 2i and 2i+1,
# from 16 on in 80h + 2(i - 16). Letters for the badges are 3x5.
L = {k: ''.join(v.split()) for k, v in {
    'A': '.#. #.# ### #.# #.#', 'B': '##. #.# ##. #.# ##.', 'C': '### #.. #.. #.. ###', 'E': '### #.. ##. #.. ###',
    'G': '### #.. #.# #.# ###', 'I': '### .#. .#. .#. ###', 'M': '#.# ### ### #.# #.#', 'N': '##. #.# #.# #.# #.#',
    'P': '##. #.# ##. #.. #..', 'S': '### #.. ### ..# ###', 'T': '### .#. .#. .#. .#.', 'V': '#.# #.# #.# #.# .#.', 'X': '#.# #.# .#. #.# #.#',
    '2': '### ..# ### #.. ###', '4': '#.# #.# ### ..# ..#', '6': '### #.. ### #.# ###'}.items()}
assert all(len(v) == 15 for v in L.values())
def badge(t):
    g = [[0] * 12 for _ in range(8)]
    for x in range(11):
        for y in range(1, 8): g[y][x] = 1
    x0 = 2 if len(t) == 2 else 0
    for i, ch in enumerate(t):
        for r in range(5):
            for c in range(3):
                if L[ch][r * 3 + c] == '#': g[2 + r][x0 + i * 4 + c] = 0
    return [''.join('#' if v else '.' for v in row) for row in g]
def pic(s):
    lines = s.split('\n')[1:]                                                    # from the line after '''
    while len(lines) > 8 and lines[-1].strip() == '':
        lines.pop()
    assert len(lines) <= 8, s
    rows = [r.ljust(12)[:12] for r in lines + [''] * (8 - len(lines))]
    return [r.replace(' ', '.') for r in rows]
BLANK = ['.' * 12] * 8
ICONS = [BLANK,
    pic('''
 ###
##########
#        #
#        #
#        #
##########

'''), pic('''
    #
   ###
  # # #
    #
    #
    ######


'''), pic('''
 ########
 #      #
 #      #
 #      #
 ########
   ####
##########
'''), badge('CV'), badge('SG'), badge('SMS'), badge('GG'), badge('MSX'), badge('MX2'), badge('NES'), badge('PCE'), badge('VEC'),
    pic('''
  ######
  #  # #
  # #  #
  #  # #
  # #  #
  #  # #
  ######
'''), badge('AGI'), badge('SCI'),
    pic('''
 # # # # #
##########
#        #
##       #
#        #
##########
 # # # # #
'''), pic('''
##########
##  ### ##
##  ### ##
##########
#        #
#        #
##########
'''), badge('BAS'),
    pic('''
  #######
 # # # ##
#       #
#       #
#       #
#       #
#########
'''), pic('''
 #       #
#  #   #  #
# #  #  # #
# #  #  # #
#  #   #  #
 #   #   #
     #
    ###
'''), pic('''
    ##
 ## ## ##
 ########
###    ###
###    ###
 ########
 ## ## ##
    ##
'''), pic('''
  #
  ###
  #####
  #######
  #####
  ###
  #

'''), badge('TXT'), BLANK,                                                          # 23: text, 24: none
    badge('GB'), badge('NAP'), badge('SNS'),                                    # 25, 26: a .nap, 27: Super Nintendo
    pic('''
##########
#        #
#  ##    #
#  ####  #
#  ##    #
#        #
##########
'''), pic('''
  ######
 #  ##  #
#   ##   #
##########
#   ##   #
 #  ##  #
  ######
'''), pic('''
 #########
### #######
#   ### # #
### #######
###########
##       ##
#         #
'''), badge('C64')]                                                             # 28: video, 29: web, 30: a game, 31
assert len(ICONS) <= 32
ICONS += [BLANK] * (32 - len(ICONS))
ICONB = []
for g in ICONS:
    for half in (0, 6):
        ICONB += [sum(0x80 >> c for c in range(6) if row[half + c] == '#') for row in g]
# As the patterns of text mode: 16 icons, the font, 16 icons, the font inverted. 6 dots: bits 7-2.
GLYPHS = bytes(b & 0xFC for b in ICONB[:256] + FONT + ICONB[256:] + [x ^ 0xFF for x in FONT])
assert len(GLYPHS) == 2048
subprocess.check_call(['sjasmplus', '--nologo', 'nabumenu.asm'])
rom = open('nabumenu.bin', 'rb').read()
assert len(rom) == 0x1400
used = len(rom.rstrip(b'\0'))
with open('../../../include/drivers/NABU/NabuMenuRom.h', 'w', newline='\n') as o:
    o.write('// Generated by drivers/NABU/menu/mkmenu.py from nabumenu.asm - do not edit.\n'
            '#ifndef NABUMENUROM_H\n#define NABUMENUROM_H\n\n#define NABU_MENU_ROM_SIZE      0x1400\n\n'
            'static const uint8_t nabuMenuRom[] = {\n')
    for i in range(0, used, 16):
        o.write('    ' + ', '.join('0x%02X' % b for b in rom[i:i+16]) + ',\n')
    o.write('};\n\n// The glyphs it asks for (NMENU_CMD_FONT).\nstatic const uint8_t nabuMenuGlyphs[2048] = {\n')
    for i in range(0, 2048, 16):
        o.write('    ' + ', '.join('0x%02X' % b for b in GLYPHS[i:i+16]) + ',\n')
    o.write('};\n\n#endif  // NABUMENUROM_H\n')
os.remove('nabumenu.bin')
print(used, 'bytes')
# The boot ROM (the network adapter, floppy and hard disks).
open('nabufont.bin', 'wb').write(bytes(b & 0xFC for b in FONT))
subprocess.check_call(['sjasmplus', '--nologo', 'nabuboot.asm'])
rom = open('nabuboot.bin', 'rb').read()
assert len(rom) == 0x1000
used = len(rom.rstrip(b'\0'))
with open('../../../include/drivers/NABU/NabuBootRom.h', 'w', newline='\n') as o:
    o.write('// Generated by drivers/NABU/menu/mkmenu.py from nabuboot.asm - do not edit.\n'
            '#ifndef NABUBOOTROM_H\n#define NABUBOOTROM_H\n\n#define NABU_BOOT_ROM_SIZE      0x1000\n'
            '#define NABU_BOOT_ROM_DEVICE    3       // Where the device goes: 0 the network adapter, 1 a floppy, 2 a hard disk.\n\n'
            'static const uint8_t nabuBootRom[] = {\n')
    for i in range(0, used, 16):
        o.write('    ' + ', '.join('0x%02X' % b for b in rom[i:min(i + 16, used)]) + ',\n')
    o.write('};\n\n#endif  // NABUBOOTROM_H\n')
os.remove('nabuboot.bin'); os.remove('nabufont.bin')
print('boot ROM', used, 'bytes')
