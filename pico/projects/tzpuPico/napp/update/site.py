# The website's folder, for GitHub Pages: what update.nap reads, and pages to look at and download from.
#   python site.py [folder of .nap files] [website folder] [folder of screensavers]
# The .nap files of napp/build/plugins go to docs/plugins/ with their index.txt, and update.nap to docs/. The pages are made
# from each plugin's folder in napp/: about.txt (lines of "key: value", then an icon of 12 x 12) and screen.png, a picture of
# its TV/NABU menu. The screensavers (napp/build/savers, by savers/build.sh; savers/<name>.png a picture of each) go to
# docs/screensavers/ in the same way. Only what may be given out belongs there. A plugin without them gets a plain page. It only writes to that folder: commit and push docs/ to publish
# it. The firmware (firmware/NabuZ80_0x10020000.bin, from 0.309 on: an older one has NABU's ROMs in it) goes to docs/firmware/.
# In the repository's settings on GitHub: Pages, deploy from a branch, main, /docs. With a repository of your own, its
# name goes in REPO here and in update.c's WEB_HOST and WEB_PATH.
import filecmp, hashlib, html, io, os, re, shutil, sys, tarfile, textwrap, zipfile
from urllib.parse import quote
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from server import entry, index, naps, saver, savers

REPO = 'https://github.com/gtampdotcom/NABU-RP'
SRC = REPO + '/tree/main/pico/projects/tzpuPico/napp'
HERE = os.path.dirname(os.path.abspath(__file__))
NAPP = os.path.dirname(HERE)
src = sys.argv[1] if len(sys.argv) > 1 else os.path.join(NAPP, 'build', 'plugins')
out = sys.argv[2] if len(sys.argv) > 2 else os.path.normpath(os.path.join(NAPP, '..', '..', '..', '..', 'docs'))
ssrc = sys.argv[3] if len(sys.argv) > 3 else os.path.join(NAPP, 'build', 'savers')
plug = os.path.join(out, 'plugins')
sav = os.path.join(out, 'screensavers')
def pngsize(f):
    with open(f, 'rb') as h:
        b = h.read(24)
    return int.from_bytes(b[16:20], 'big'), int.from_bytes(b[20:24], 'big')
TYPES = ['Consoles', 'Computers', 'Arcade', 'Games', 'Tools']
E = html.escape


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w', newline='\n', encoding='utf8') as f:
        f.write(text)


def about(n, title):
    a = {'name': title, 'type': 'Tools', 'short': '', 'icon': []}
    p = os.path.join(NAPP, n, 'about.txt')
    if os.path.exists(p):
        key = None
        for l in open(p, encoding='utf8').read().splitlines():
            if key == 'icon':
                a['icon'].append(l)
            else:
                key, v = l.split(':', 1)
                if key != 'icon':
                    a[key] = v.strip()
    return a


def icon(a):
    # A row's dots that are next to each other as one rectangle.
    d = ''
    for y, r in enumerate(a['icon']):
        x = 0
        while x < len(r):
            w = len(r[x:]) - len(r[x:].lstrip('#'))
            if w:
                d += 'M%d %dh%dv1h-%dz' % (x, y, w, w)
            x += w or 1
    return '<svg class="icon t-%s" viewBox="-2 -2 16 16" aria-hidden="true" shape-rendering="crispEdges"><path d="%s"/></svg>' % (a['type'].lower(), d)


def page(title, body, up, here=''):
    nav = ''.join('<a href="%s%s"%s>%s</a>' % (up, h, ' aria-current="page"' if t == here else '', t)
                  for h, t in (('index.html#plugins', 'Plugins'), ('screensavers.html', 'Screensavers'), ('index.html#install', 'Install'), ('index.html#make', 'Make your own')))
    return '''<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>%s</title>
<link rel="stylesheet" href="%sstyle.css">
</head>
<body>
<header><div class="wrap"><a class="logo" href="%sindex.html">NABU<b>-RP</b></a><nav>%s<a href="%s">Source code</a></nav></div></header>
%s
<footer><div class="wrap">
<p>If you're interested in a similar cool project for the ColecoVision, check out <a href="https://parrotcart.com">parrotcart.com</a>.</p>
<p>NABU-RP is a modified derivative of the <a href="https://eaw.app">picoZ80 project</a> by Philip Smart, engineers@work (eaw.app). It is
not the original project, and its author has not endorsed it. GNU GPL v3; <a href="%s#licences-and-credits">licences and credits</a>.</p>
<p>No games and no system ROMs are included. The names of computers, consoles and games belong to their owners.</p>
</div></footer>
</body>
</html>
''' % (E(title), up, up, nav, REPO, body, REPO)


os.makedirs(plug, exist_ok=True)
lines, all_ = [], []
for n in naps(src):
    e = entry(os.path.join(src, n), n)
    if e is None:
        print('%-16s not a .nap: left out' % n)
        continue
    to = os.path.join(plug, n)
    new = not os.path.exists(to) or not filecmp.cmp(os.path.join(src, n), to, shallow=False)
    if new:
        shutil.copyfile(os.path.join(src, n), to)
    lines.append(e)
    name, size, abi, crc, ver, title = e.split('\t')
    a = about(name[:-4], title)
    a.update(id=name[:-4], file=name, size=(int(size) + 1023) // 1024, ver=ver)
    all_.append(a)
    print('%-16s %-6s %s' % (n, ver, 'written' if new else 'as it was'))
# One that is gone from the folder stays on the site until it is taken away by hand, and is told of.
for n in sorted(set(naps(plug)) - {l.split('\t')[0] for l in lines}, key=str.lower):
    print('%-16s is in %s but not in %s: not in the index' % (n, plug, src))
with open(os.path.join(plug, 'index.txt'), 'w', newline='\n', encoding='ascii') as f:
    f.write(''.join(l + '\n' for l in lines))
upd = os.path.join(NAPP, 'build', 'update', 'update.nap')
if os.path.exists(upd):
    shutil.copyfile(upd, os.path.join(out, 'update.nap'))
open(os.path.join(out, '.nojekyll'), 'w').close()
shutil.copyfile(os.path.join(HERE, 'style.css'), os.path.join(out, 'style.css'))
os.makedirs(os.path.join(out, 'img'), exist_ok=True)
hero = os.path.join(HERE, 'screen.png')
if os.path.exists(hero):
    shutil.copyfile(hero, os.path.join(out, 'img', 'update.png'))

# The boot menu: menu-<name>.png here (MAME's snapshots, cropped to 480 x 400), what each shows.
MENUSHOTS = [
    ('files', 'The SD card', 'A folder for each machine\'s games. Choose a file and its plugin opens it.'),
    ('plugins', 'Plugins', 'The emulators and tools in nabu/plugins.'),
    ('settings', 'Settings', '40 or 80 columns, autoboot, the screensaver, and what is on the main menu.'),
    ('update', 'update.nap', 'Gets the plugins and screensavers over WiFi.'),
]
mcards = ''
for n, title, text in MENUSHOTS:
    shot = hero if n == 'update' else os.path.join(HERE, 'menu-%s.png' % n)
    if os.path.exists(shot):
        shutil.copyfile(shot, os.path.join(out, 'img', 'menu-%s.png' % n))
        mcards += '<li><img src="img/menu-%s.png" width="480" height="400" alt="%s on the NABU\'s screen"><h3>%s</h3><p>%s</p></li>\n' % (
            n, E(title), E(title), E(text))
main = os.path.join(HERE, 'menu-main.png')            # The top of the page: the boot menu.
if os.path.exists(main):
    shutil.copyfile(main, os.path.join(out, 'img', 'menu-main.png'))
menusec = '<section class="wrap" id="menu">\n<h2>The boot menu</h2>\n<ul class="savers shots">\n%s</ul>\n</section>\n' % mcards if mcards else ''

# The screensavers: a file, its name on the page and what is said of it; one that is not named here gets its file's name.
SAVERS = {
    'DigiRain by eej': ('Digital rain', 'Green letters that fall, by Erik E. Johnson.'),
    'DigiRain purple': ('Purple rain', 'The same in purple on an F18A or a PICO9918, and in magenta on a TMS9918A.'),
    'maze': ('Maze', 'A walk through a brick maze, a new one after a while.'),
    'plasma': ('Plasma', 'Waves of colour that run into each other, and change. More colours on an F18A or a PICO9918.'),
    'stars': ('Stars', 'A flight through the stars.'),
    'mandel': ('Mandelbrot', 'A zoom into the Mandelbrot set, its colours turning; then another place.'),
    'life': ('Game of Life', 'Conway\'s Game of Life, coloured by age. A new world comes when it settles.'),
    'pipes': ('Pipes', 'Pipes that grow through a room until it is full, and start again.'),
    'mystify': ('Mystify', 'Two shapes that bounce about, with trails.'),
    'toasters': ('Winged Toasters', 'Toasters with wings, and their toast, flying by.'),
    'fishtank': ('Fish Tank', 'Six kinds of fish, weeds, bubbles and a castle.'),
    'ball': ('Checkered Ball', 'A red and white ball that spins and bounces in a room.'),
    'fireworks': ('Fireworks', 'Fireworks over a town by the water, with a finale now and then.'),
    'solids': ('Wireframe Solids', 'Ten solids that tumble, drift and turn into each other. In rainbow colours on an F18A or a PICO9918.'),
    'lava': ('Lava Lamp', 'Three lamps whose wax rises, joins and splits. Their colours change on an F18A or a PICO9918.'),
    'snowfall': ('Snowfall', 'Snow that settles on a village until all is white; then another village.'),
    'flytext': ('Flying Text', 'Thick letters turn and bounce about. They say NABU, or your own words: the first line of nabu/screensavers/flytext.txt.'),
    'bounce': ('Bouncing Logo', 'A NABU sign goes from wall to wall and changes colour at each. Now and then it meets a corner exactly.'),
    'city': ('Starry Night', 'A town at night: its windows light up one by one, cars go by, and there is a shooting star now and then.'),
    'storm': ('Lightning Storm', 'Rain, clouds and forked lightning over the hills.'),
    'worms': ('Worms', 'Seven striped worms wriggle over the screen.'),
    'kaleido': ('Kaleidoscope', 'Coloured glass turns between mirrors.'),
    'spiro': ('Spirograph', 'A wheel rolls in a ring and draws its curves, line by line.'),
    'tunnel': ('Tunnel', 'A flight down a tube that bends and twists.'),
    'mountain': ('Fractal Landscape', 'Mountains, lakes and islands, drawn from the far ones to the near ones. Others each time, by day or by night.'),
    'fire': ('Fire', 'A wood fire along the bottom of the screen, with sparks.'),
    'clock': ('Clock', 'A clock with hands, the time and the date. The time comes from the network; put your hours from UTC (such as +10 or -5) in nabu/screensavers/clock.txt.'),
    'planets': ('Solar System', "The planets go round the sun, with moons, Saturn's rings and a comet."),
    'ants': ('Ant Farm', 'Ants dig a nest and carry the soil up, crumb by crumb.'),
    'train': ('Train Journey', "Hills, villages, bridges and tunnels go by a train's window."),
    'cube': ('Puzzle Cube', 'A cube of coloured squares is mixed up, and put right again turn by turn.'),
    'globe': ('Spinning Globe', 'The Earth turns through day and night, its towns lit in the dark, and the moon goes round it.'),
}
scards, nsav = '', 0
if os.path.isdir(ssrc):
    os.makedirs(sav, exist_ok=True)
    for n in savers(ssrc):
        shutil.copyfile(os.path.join(ssrc, n), os.path.join(sav, n))
        base = os.path.splitext(n)[0]
        name, text = SAVERS.get(base, (base, ''))
        src = 'savers/digirain' if base.startswith('DigiRain') else base        # Its source's folder in napp/, linked if it is there.
        source = ''
        if os.path.isdir(os.path.join(NAPP, src)):
            source = ' &middot; <a href="https://github.com/gtampdotcom/NABU-RP/tree/main/pico/projects/tzpuPico/napp/%s" aria-label="Source code of %s">Source</a>' % (src, E(name))
        pic, shot = '', os.path.join(NAPP, 'savers', base + '.png')
        if os.path.exists(shot):
            to = 'saver-%s.png' % base.replace(' ', '-').lower()
            shutil.copyfile(shot, os.path.join(out, 'img', to))
            pic = '<img src="img/%s" width="512" height="384" alt="%s on the NABU\'s screen">' % (to, E(name))
        scards += '<li>%s<h3>%s</h3><p>%s</p><p><a href="screensavers/%s" download>Download</a>%s <span class="small">%d KB</span></p></li>\n' % (
            pic, E(name), E(text), quote(n), source, (os.path.getsize(os.path.join(ssrc, n)) + 1023) // 1024)
        nsav += 1
    for n in os.listdir(ssrc):
        if n.upper().endswith('LICENSE.TXT'):
            shutil.copyfile(os.path.join(ssrc, n), os.path.join(sav, n))
    for n in sorted(set(savers(sav)) - set(savers(ssrc)), key=str.lower):
        print('%-16s is in %s but not in %s: not in the index' % (n, sav, ssrc))
    with open(os.path.join(sav, 'index.txt'), 'wb') as f:
        f.write(index(ssrc, savers, saver))
# The system ROMs: the folder in nabu/plugins/, the name, its size, the SHA-1 of the dump NABU-RP was tested with (test.py's
# romdirs-*, and the Apple IIe's and Intellivision's own tests), and what that is.
ROMS = [
    ('Adam', 'adam', 'MAME\'s <code>adam.zip</code> in the same folder works in place of the three files.', [
        ('os7.rom', 8192, '45bedc4cbdeac66c7df59e9e599195c778d86a92', 'The ColecoVision\'s BIOS, which the Adam has too'),
        ('wp.rom', 32768, 'd4aec4efe1431e56fe52d83baf9118542c525255', 'SmartWriter'),
        ('eos.rom', 8192, 'ad3c20ef444f10af7ae8eb75c81e500d9b1bba3d', 'EOS-6, the first 8K of its ROM')]),
    ('Amstrad CPC', 'cpc', 'MAME\'s <code>cpc6128.zip</code> in the same folder works in place of the two files.', [
        ('cpc6128.rom', 32768, '5977adbad3f7c1e0e082cd02fe76a700d9860c30', 'The CPC 6128\'s OS and BASIC 1.1 (English)'),
        ('amsdos.rom', 16384, '39102c8e9cb55fcc0b9b62098780ed4a3cb6a4bb', 'For disks: AMSDOS')]),
    ('Apple IIe', 'apple2e', '', [
        ('AppleIIe.rom', 16384, 'b8ea90abe135a0031065e01697c4a3a20d51198b', 'The computer\'s ROM (Platinum, enhanced)'),
        ('apple2e-character.rom', 4096, 'b2b5d87f52693817fc747df087a4aa1ddcdb1f10', 'Its characters (342-0265-A)'),
        ('AppleIIe_DiskII.rom', 256, 'd4181c9f046aafc3fb326b381baac809d9e38d16', 'The Disk II\'s')]),
    ('Atari 5200', 'atari5200', 'MAME\'s <code>a5200.zip</code> in the same folder works in place of the file.', [
        ('5200.rom', 2048, '6ad7a1e8c9fad486fbec9498cb48bf5bc3adc530', 'The console\'s BIOS')]),
    ('Atari 800XL', 'atari8', 'MAME\'s <code>a800xl.zip</code> in the same folder works in place of the two files. Without BASIC it starts as an 800XL with OPTION held.', [
        ('atarixl.rom', 16384, 'ae4f523ba08b6fd59f3cae515a2b2410bbd98f55', 'The 800XL\'s OS, revision 2'),
        ('ataribas.rom', 8192, '3693c9cb9bf3b41bae1150f7a8264992468fc8c0', 'Optional: BASIC, revision C')]),
    ('Atari Lynx', 'lynx', '', [
        ('lynxboot.img', 512, 'e4ed47fae31693e016b081c6bda48da5b70d7ccb', 'The Lynx\'s boot ROM')]),
    ('Bally Astrocade', 'astrocade', 'MAME\'s <code>astrocde.zip</code> in the same folder works in place of the file.', [
        ('astro.bin', 8192, 'b902c941997c9d150a560435bf517c6a28137ecc', 'The console\'s ROM, with its built-in games')]),
    ('Channel F', 'channelf', 'MAME\'s <code>channelf.zip</code> in the same folder works in place of the two files.', [
        ('sl31253.bin', 1024, '81193965a374d77b99b4743d317824b53c3e3c78', 'The console\'s first ROM'),
        ('sl31254.bin', 1024, '8f70d1b74483ba3a37e86cf16c849d601a8c3d2c', 'Its second: Tennis and Hockey')]),
    ('CoCo 3', 'coco3', 'MAME\'s <code>coco3.zip</code> and <code>coco_fdc_v11.zip</code> in the same folder work in place of the two files.', [
        ('coco3.rom', 32768, 'e0d82953fb6fd03768604933df1ce8bc51fc427d', 'The Color Computer 3\'s BASIC (NTSC)'),
        ('disk11.rom', 8192, '10bdc5aa2d7d7f205f67b47b19003a4bd89defd1', 'For disks and hard disks: Disk BASIC 1.1')]),
    ('ColecoVision', 'coleco', 'The ColecoVision is part of the firmware, so there is no plugin for it. FujiNet games needs this file too, for the ColecoVision\'s games.', [
        ('coleco.rom', 8192, '45bedc4cbdeac66c7df59e9e599195c778d86a92', 'The console\'s BIOS')]),
    ('Commodore 64', 'c64', 'MAME\'s <code>c64.zip</code> in the same folder works in place of the three files.', [
        ('basic.901226-01.bin', 8192, '79015323128650c742a3694c9429aa91f355905e', 'BASIC'),
        ('kernal.901227-03.bin', 8192, '1d503e56df85a62fee696e7618dc5b4e781df1bb', 'The KERNAL, revision 3'),
        ('characters.901225-01.bin', 4096, 'adc7c31e18c7c7413d54802ef2f4193da14711aa', 'The characters')]),
    ('CreatiVision', 'creativision', 'MAME\'s <code>crvision.zip</code> in the same folder works in place of the file.', [
        ('bioscv.rom', 2048, '5ac620c529e4965efb5560fe824854a44c983757', 'The console\'s BIOS')]),
    ('Heathkit H89', 'h89', 'MAME\'s <code>h89.zip</code> in the same folder works in place of the four files.', [
        ('mtr90.rom', 4096, 'd6f3d71ff270a663003ec18a3ed1fa49f627123a', 'The monitor, MTR-90'),
        ('h17.rom', 2048, '0c0ee95d7cb1a760f924769e10c0db1678f2435c', 'The disk drives\' ROM'),
        ('h19.rom', 4096, 'fb4093d5b763be21a9580a0defebed664b1f7a7b', 'The terminal\'s program'),
        ('h19font.rom', 2048, '130fb4ea8754106340c318592eec2d8a0deaf3d0', 'The terminal\'s characters')]),
    ('Intellivision', 'intv', '', [
        ('exec.bin', 8192, '5a65b922b562cb1f57dab51b73151283f0e20c7a', 'The Executive ROM'),
        ('grom.bin', 2048, 'f9608bb4ad1cfe3640d02844c7ad8e0bcd974917', 'The graphics ROM'),
        ('ivoice.bin', 2048, '618563e512ff5665183664f52270fa9606c9d289', 'Optional: Intellivoice speech')]),
    ('MSX and MSX2', 'msx', 'MSX is part of the firmware, so there is no plugin for it. Cartridges run without these files, with the free C-BIOS that is built in. <code>.bas</code> programs need the ROMs of their machine.', [
        ('msxbios.rom', 32768, '302afb5d8be26c758309ca3df611ae69cced2821', 'An MSX1\'s BIOS and BASIC (Canon V-20 and others)'),
        ('msx2.rom', 32768, '6103b39f1e38d1aa2d84b1c3219c44f1abb5436e', 'An MSX2\'s BIOS and BASIC (Philips NMS 8250)'),
        ('msx2ext.rom', 16384, '5c1f9c7fb655e43d38e5dd1fcc6b942b2ff68b02', 'The same MSX2\'s extension ROM'),
        ('nextor.rom', 131072, 'd03ea188cb0d6cfcb07a02fcc8ec01896a3a7fb7', 'Optional, for disks: Nextor 2.1.4 for the Sunrise IDE')]),
    ('Odyssey 2', 'odyssey2', 'MAME\'s <code>odyssey2.zip</code> in the same folder works in place of the file. Optional, for The Voice: O2EM\'s recordings, <code>E480.WAV</code> to <code>EE96.WAV</code>, in a folder <code>voice</code> in there, or its speech ROMs, <code>sp0256b-019.bin</code> (2K) and <code>spr128-003.bin</code> (16K), next to <code>o2rom.bin</code>.', [
        ('o2rom.bin', 1024, 'b2e1955d957a475de2411770452eff4ea19f4cee', 'The console\'s BIOS')]),
    ('Ohio Scientific C1P', 'c1p', 'MAME\'s <code>c1p.zip</code> in the same folder works in place of the files.', [
        ('basus01.u9', 2048, 'b41bf24b4470b6e969d32fe48d604637276f846e', 'BASIC, 1 of 4'),
        ('basus02.u10', 2048, '1397f0dc170c16c8e0c7d02e63099e986e86385b', 'BASIC, 2 of 4'),
        ('basus03.u11', 2048, 'f5e8ee93a5e0656657d0cc60ef44e8a24b8b0a80', 'BASIC, 3 of 4'),
        ('basus04.u12', 2048, '71f210163e4268cba2dd78a97c4d8f5dcebf980e', 'BASIC, 4 of 4'),
        ('monde01.u13', 2048, '4a0241c4015b94c436d0f0f58b3dd9d5207cd847', 'The monitor'),
        ('chgsup2.u41', 2048, '87c6271497c5b00a974d905766e91bb965180594', 'The characters'),
        ('basic3.rom', 2048, '11407eb24d1ba7afb889b7677c987e8be1a61aab', 'Optional: BASIC 3 of 4 without its fault with strings')]),
    ('PMD 85', 'pmd85', 'MAME\'s <code>pmd851.zip</code> in the same folder works in place of the two files.', [
        ('pmd85-1.bin', 4096, 'afa3ec0d03228adc5287a4cba905ce7ad0497dff', 'The monitor'),
        ('pmd85-1.bas', 9216, '3bd0f92f37a3f2ee539916dc75508bda37433a72', 'BASIC-G')]),
    ('RCA Studio II', 'studio2', 'MAME\'s <code>studio2.zip</code> in the same folder works in place of the file.', [
        ('studio2.rom', 2048, 'f2650dacc9daab06b9fdf0e7748e977b2907010c', 'The console\'s ROM, with its five games')]),
    ('TI-99/4A', 'ti99', '', [
        ('994arom.bin', 8192, '6541705116598ab462ea9403c00656d6353ceb85', 'The console\'s ROM'),
        ('994agrom.bin', 24576, '0c5eaad0093ed89e9562a2c0ee6a370bdc9df439', 'The console\'s GROMs'),
        ('spchrom.bin', 32768, '382292295c00dff348d7e17c5ce4da12a1d87763', 'Optional: the speech synthesizer\'s'),
        ('disk.bin', 8192, 'ed91d48c1eaa8ca37d5055bcf67127ea51c4cad5', 'Optional: the disk controller\'s, for .dsk disks')]),
    ('TRS-80 Model II', 'trs80m2', 'MAME\'s <code>trs80m2.zip</code> in the same folder works in place of the two files.', [
        ('boot.rom', 2048, 'aee0625bcbd8620b28ab705e15ad9bea804c8476', 'The ROM that starts a disk'),
        ('font.rom', 2048, '32a29dc202b7fcf21838289cc3bffc51ef943dab', 'The characters')]),
    ('Vectrex', 'vectrex', '', [
        ('vectrex.rom', 8192, '77a220d5d98846b606dff608f7b5d00183ec3bab', 'The console\'s ROM (284001-1)')]),
    ('VIC-20', 'vic20', 'MAME\'s <code>vic20.zip</code> and <code>vic20p.zip</code> in the same folder work in place of the files. One of the two KERNALs is enough: with both, NTSC and PAL games run at their own speed.', [
        ('basic.901486-01.bin', 8192, '587d1e90950675ab6b12d91248a3f0d640d02e8d', 'BASIC'),
        ('kernal.901486-06.bin', 8192, '06de7ec017a5e78bd6746d89c2ecebb646efeb19', 'The KERNAL of the NTSC machine'),
        ('kernal.901486-07.bin', 8192, 'ce0137ed69f003a299f43538fa9eee27898e621e', 'The KERNAL of the PAL machine'),
        ('characters.901460-03.bin', 4096, '4fd85ab6647ee2ac7ba40f729323f2472d35b9b4', 'The characters')]),
    ('ZX Spectrum', 'zx', 'MAME\'s <code>specpls2.zip</code> in the same folder works in place of <code>plus2.rom</code>. Tapes and snapshots need only that one.', [
        ('plus2.rom', 32768, '8cafb292af58617907b9e6b9093d3588a75849b8', 'The Spectrum 128K +2\'s ROM (English)'),
        ('trdos.rom', 16384, '21695e3f2a8f796386ce66eea8a246b0ac44810c', 'For .trd, .scl and .fdi disks: TR-DOS 5.03')]),
]
# Where games go: folders whose name says what a .bin or .rom in them is (NabuMenu.c menuFolders, and the plugins'
# folder= and kind= in their manifests). The first name is the zip's folder. Names, files anywhere, files only there.
GAMES = [
    ('Adam', ['adam', 'coleco-adam', 'colecoadam'], '.ddp', '.dsk .zip'),
    ('Amstrad CPC', ['cpc', 'amstrad', 'cpc6128', 'amstradcpc'], '.cpr', '.dsk .rom .zip'),
    ('Apple IIe', ['apple2e', 'apple2', 'appleii', 'appleiie'], '.do .po .nib .hdv .2mg', '.dsk .zip'),
    ('Arcadia 2001', ['arcadia', 'arcadia2001', 'emerson'], '', '.bin .rom .zip'),
    ('Atari 2600', ['atari2600', 'atari 2600', 'atari-2600', 'a2600', '2600', 'vcs', 'atari vcs'], '.a26', '.bin .rom'),
    ('Atari 5200', ['atari5200', 'atari-5200', 'a5200', '5200'], '.a52', '.bin .rom .car .zip'),
    ('Atari 7800', ['atari7800', 'atari-7800', 'a7800', '7800'], '.a78', '.bin .zip'),
    ('Atari 800XL', ['atari8bit', 'atari8', 'atari800', 'atari800xl', 'atarixl', 'a8bit', 'a800', 'atari-8bit'], '.atr .xex .xfd .car', '.com .rom .bin'),
    ('Atari Lynx', ['lynx', 'atarilynx', 'atari-lynx'], '.lnx .lyx', '.o .zip'),
    ('Bally Astrocade', ['astrocade', 'bally', 'astrocde'], '', '.bin .rom .zip'),
    ('Channel F', ['channelf', 'chanf', 'fairchild'], '', '.bin .chf .rom .zip'),
    ('CoCo 3', ['coco3', 'coco', 'coco2', 'trs80coco'], '', '.ccc .rom .dsk .vdk .jvc .vhd .zip'),
    ('ColecoVision', ['coleco', 'colecovision', 'cv'], '.col', '.bin .rom'),
    ('CreatiVision', ['creativision', 'crvision', 'funvision', 'wizzard'], '', '.bin .rom .zip'),
    ('Game Boy and Game Boy Color', ['gb', 'gbc', 'gameboy', 'game boy', 'gameboy color', 'game boy color', 'dmg', 'cgb'], '.gb .gbc', '.bin .rom'),
    ('Game Gear', ['gg', 'gamegear', 'game gear'], '.gg', '.bin .rom'),
    ('Heathkit H89', ['h89', 'heathkit', 'heath'], '.h8d', '.zip'),
    ('Intellivision', ['intv', 'intellivision', 'inty'], '.int .itv', '.bin .rom .zip'),
    ('Master System', ['sms', 'mastersystem', 'master system'], '.sms', '.bin .rom'),
    ('MSX', ['msx', 'msx1'], '.rom .bas', '.bin'),
    ('MSX2', ['msx2', 'msx2+'], '.mx2 .mxd', '.rom .bin .dsk .bas'),
    ('NES', ['nes', 'famicom'], '.nes', '.bin .rom'),
    ('Odyssey 2', ['odyssey2', 'o2', 'videopac', 'g7000'], '', '.bin .rom .o2 .zip'),
    ('Ohio Scientific C1P', ['c1p', 'osi', 'osic1p', 'superboard'], '.65d', '.bas .txt .lod .zip'),
    ('PC (DOS)', ['pc', 'dos'], '.ima .vfd', '.img'),
    ('PC Engine', ['pce', 'pcengine', 'pc engine', 'tg16', 'turbografx', 'turbografx-16'], '.pce', '.bin .rom'),
    ('PMD 85', ['pmd85', 'pmd-85', 'pmd'], '', '.rmm .mrm .ptp .pmd .zip'),
    ('RCA Studio II', ['studio2', 'studioii', 'rca'], '', '.st2 .bin .rom .zip'),
    ('SG-1000', ['sg1000', 'sg', 'sg-1000'], '.sg', '.bin .rom'),
    ('SNES', ['snes', 'sfc', 'super nintendo', 'super famicom'], '.sfc .smc', '.bin .rom'),
    ('TI-99/4A', ['ti99', 'ti-99', 'ti994a', 'ti-994a', 'ti99_4a', 'ti-99_4a', 'ti-99-4a', 'ti99-4a'], '.ctg', '.dsk .zip .bin .c .d .g'),
    ('TRS-80 Model II', ['trs80m2', 'model2', 'trs-80-model-ii'], '', '.imd .dsk .img .zip'),
    ('Vectrex', ['vectrex', 'vec'], '.vec .gam', '.bin .rom'),
    ('VIC-20', ['vic20', 'vic-20', 'vic1001', 'vc20'], '', '.crt .prg .tap .d64 .t64 .a0 .b0 .20 .40 .60 .70 .bin .rom .zip'),
    ('ZX Spectrum', ['zx', 'spectrum', 'zxspectrum', 'sinclair'], '', '.tap .tzx .z80 .sna .szx .sp .trd .scl .fdi .zip'),
]
ANYWHERE = [
    ('Commodore 64', '.d64 .t64 .prg'), ('Doom', 'a .wad'), ('Sierra AGI games', 'a folder with LOGDIR, or a .zip of it'),
    ('Sierra SCI games', 'a folder with RESOURCE.MAP'), ('Another World', 'a folder with BANK01 or MEMLIST.BIN'), ('Flashback', 'a folder with LEVEL1.MAP'),
    ('Arcade games', "MAME's asteroid.zip, galaga.zip, gauntlet.zip, gng.zip, mspacman.zip or pacman.zip"), ('NABU programs', '.nabu'), ('Text', '.txt and the like'),
    ('Videos', '.mpg .nvid'), ('Web pages', '.htm .html .url'),
]
def gameread(n, names, any_, only):
    w = lambda x, pad='': '\n'.join(textwrap.wrap(x, 39, initial_indent=pad, subsequent_indent=pad, break_on_hyphens=False)) + '\n'
    x = n + ' games\n\n' + w('Put your own %s games in this folder. None are included.' % n) + '\n'
    x += (w('Anywhere in the nabu folder: %s' % any_) if any_ else '') + w('Only in a folder like this one: %s' % only) + '\n'
    x += w('This folder can have any of these names. Upper and lower case do not matter, but spaces and dashes do: use one exactly as it is here.') + '\n'
    x += ''.join('  %s\n' % k for k in names) + '\n'
    x += w('It can be inside another folder, for example nabu/games/%s, and have folders of its own. A .zip with one game in it works too.' % names[0])
    return x.replace('\n', '\r\n').encode('ascii')

# Each folder's readme.txt in the zip: for the menu's text viewer too, so no line is longer than 40.
def romread(n, k, t, fs):
    w = lambda x, pad='': '\n'.join(textwrap.wrap(re.sub('<[^>]+>', '', html.unescape(x)), 39, initial_indent=pad, subsequent_indent=pad, break_on_hyphens=False)) + '\n'
    if k == 'msx':
        say = 'You can put your own MSX system ROMs in this folder.'
    else:
        say = 'Put your own %s ROM%s in this folder.' % (n, '' if len(fs) == 1 else 's')
    x = n + ' system ROMs\n\n' + w(say + (' It is not included.' if len(fs) == 1 else ' They are not included.')) + '\n'
    if t:
        x += w(t) + '\n'
    for f, size, sha, what in fs:
        x += f + '\n' + w(what, '  ') + '  %s bytes. SHA-1:\n%s\n\n' % (format(size, ','), sha)
    return (x + w('The names must be as above. Upper and lower case do not matter. The SHA-1 is of the file this was tested with: another version may work too, if it has the same size.')
            + '\n' + w('Games do not go here: put them in any other folder of the nabu folder, for example nabu/%s%s.' % (k, ', or nabu/msx2 for MSX2 games' if k == 'msx' else ''))).replace('\n', '\r\n').encode('ascii')

# All of it in one zip, laid out as the SD card: extract it onto the card. The same files give the same zip, whatever the day.
ZIP = 'NABU-RP-sdcard.zip'
TAR = 'NABU-RP-sdcard.tar'                              # The same: the board's File Manager unpacks a .tar that is uploaded.
ROOT = os.path.normpath(os.path.join(NAPP, '..'))
zips = [('nabu/update.nap', os.path.join(out, 'update.nap'))]
zips += [('nabu/plugins/' + a['file'], os.path.join(plug, a['file'])) for a in all_]
zips += [('nabu/screensavers/' + n, os.path.join(sav, n)) for n in (savers(ssrc) if nsav else [])]
zips += [('NABU-RP licences/' + to, os.path.join(*at)) for to, at in (
    ('NABU-RP and picoZ80 - NOTICE.txt', (ROOT, 'NOTICE')), ('NABU-RP and picoZ80 - GPL.txt', (ROOT, 'LICENSE-SOFTWARE.txt')),
    ('BearSSL (update.nap).txt', (NAPP, 'bearssl', 'LICENSE.txt')), ('Doom.txt', (NAPP, 'doom', 'doom', 'COPYING')),
    ('Galaga.txt', (NAPP, 'galaga', 'galaga', 'LICENSE')), ('Galaga, Ms. Pac-Man and Ghosts\'n Goblins (MAME and others).txt', (NAPP, 'galaga', 'galaga', 'THIRD-PARTY.md')), ('Vectrex (Parrot Cart).txt', (NAPP, 'vectrex', 'LICENSE.parrot-vectrex')),
    ('CoCo 3 characters (MAME).txt', (NAPP, 'coco3', 'LICENSE.mame')),
    ('DigiRain.txt', (sav, 'DigiRain-LICENSE.txt'))) if os.path.exists(os.path.join(*at))]
ztext = '''NABU-RP: the plugins and screensavers for the SD card of a picoZ80 in a NABU PC
%s

From the .zip: copy the nabu folder onto the SD card. If there is a nabu folder
already, let the computer merge the two. From the .tar: the board's File Manager
does that by itself. Your games, settings and other files stay. Files of the
same name are replaced, so a plugin that is newer on your card goes back to the
version here.

The board needs the NABU-RP firmware: see "Install" on the website.

  nabu/update.nap      updates all of this over WiFi or the network adapter
  nabu/plugins         %d plugins; the menu opens their files by itself
  nabu/screensavers    %d screensavers; choose one in the boot menu's Settings

No games and no system ROMs are included. The other folders in nabu are for your
games: the name of a folder says what machine a .bin or .rom in it is for. The
readme.txt in each says which files go there and the other names that folder can
have, as games.html on the website does. The folders in nabu/plugins are for your
own system ROMs: the readme.txt in each has their names, sizes and hashes, as
roms.html on the website does. Source code and credits:
%s
The "NABU-RP licences" folder is for reading: the board does not use it.
''' % (REPO.replace('https://github.com/gtampdotcom/', 'https://gtampdotcom.github.io/') + '/', len(all_), nsav, REPO)
with zipfile.ZipFile(os.path.join(out, ZIP), 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as z, tarfile.open(os.path.join(out, TAR), 'w', format=tarfile.USTAR_FORMAT) as tar:
    for to, data in [('NABU-RP readme.txt', ztext.replace('\n', '\r\n').encode())] + [(to, open(p, 'rb').read()) for to, p in zips] + [('nabu/plugins/%s/readme.txt' % k, romread(n, k, t, fs)) for n, k, t, fs in ROMS] + [('nabu/%s/readme.txt' % ns[0], gameread(n, ns, a, o)) for n, ns, a, o in GAMES]:
        i = zipfile.ZipInfo(to, (2026, 1, 1, 0, 0, 0))
        i.external_attr, i.create_system = 0o644 << 16, 3
        z.writestr(i, data, zipfile.ZIP_DEFLATED, 9)
        t = tarfile.TarInfo(to)
        t.size, t.mode, t.mtime = len(data), 0o644, 1767225600
        tar.addfile(t, io.BytesIO(data))
zsize = os.path.getsize(os.path.join(out, ZIP)) / 1048576
tsize = os.path.getsize(os.path.join(out, TAR)) / 1048576
ztip = 'all %d plugins, %d screensavers and update.nap' % (len(all_), nsav)
print('%s: %s, %.1f MB' % (ZIP, ztip, zsize))

# They have a page of their own; the front page says where.
if nsav:
    write(os.path.join(out, 'screensavers.html'), page('Screensavers for the NABU: NABU-RP', '''<main class="wrap">
<p class="back"><a href="index.html#screensavers">Back to the front page</a></p>
<h1>Screensavers</h1>
<p>The boot menu starts one when nothing is pressed for a while. Get them with update.nap (<b>Show the screensavers</b>), or put them in
<code>nabu/screensavers</code> on the SD card, then choose one in the menu's Settings.</p>
<ul class="savers">
%s</ul>
<p class="small">Digital rain is copyright 2023 Erik E. Johnson: <a href="screensavers/DigiRain-LICENSE.txt">its licence</a>,
<a href="%s/savers/digirain">its source with our changes</a>, and <a href="https://github.com/eej/nabudigirain">the original</a>.</p>
</main>''' % (scards, SRC), '', 'Screensavers'))
saversec = '' if not nsav else '''<section class="wrap" id="screensavers">
<h2>Screensavers</h2>
<p>There are %d for the boot menu to start when nothing is pressed for a while.</p>
<p class="buttons"><a class="button" href="screensavers.html">See the screensavers</a></p>
</section>
''' % nsav

all_.sort(key=lambda a: a['name'].lower())
# A plugin that has a game folder: what it opens, from GAMES, with every name of that folder.
PLUGDIR = {'a26': 'atari2600', 'adam': 'adam', 'arcadia': 'arcadia', 'atari5200': 'atari5200', 'c1p': 'c1p', 'channelf': 'channelf', 'h89': 'h89', 'odyssey2': 'odyssey2', 'pmd85': 'pmd85', 'studio2': 'studio2', 'trs80m2': 'trs80m2', 'apple2e': 'apple2e', 'astrocade': 'astrocade', 'atari7800': 'atari7800', 'atari8': 'atari8bit', 'coco3': 'coco3', 'cpc': 'cpc', 'creativision': 'creativision', 'lynx': 'lynx', 'gb': 'gb', 'intv': 'intv', 'nes': 'nes', 'pc': 'pc', 'pce': 'pce',
           'snes': 'snes', 'ti99': 'ti99', 'vectrex': 'vectrex', 'vic20': 'vic20', 'zx': 'zx'}
for a in all_:
    g = next((x for x in GAMES if a['id'] in PLUGDIR and x[1][0] == PLUGDIR[a['id']]), None)
    if g is not None:
        q = ['"%s"' % k if ' ' in k else k for k in g[1][1:]]
        a['opens'] = '%s%s in a folder such as nabu/%s%s' % (g[2] + ' anywhere%s; ' % (', also zipped' if 'also zipped' in a.get('opens', '') else '') if g[2] else '', g[3], g[1][0],
                     ', whose name can also be ' + (' or '.join(q) if len(q) < 3 else ', '.join(q[:-1]) + ' or ' + q[-1]) if q else '')
        a['gamedir'] = g[1][0]
for a in all_:
    shot = os.path.join(NAPP, a['id'], 'screen.png')
    pic = ''
    if os.path.exists(shot):
        shutil.copyfile(shot, os.path.join(out, 'img', a['id'] + '.png'))
        pic = '''<figure class="crt"><img src="../../img/%s.png" width="%d" height="%d" alt="%s">
<figcaption>%s</figcaption></figure>''' % ((a['id'], *pngsize(shot), E(a['picture']), E(a['picture'])) if 'picture' in a else     # about.txt's: not the menu.
            (a['id'], *pngsize(shot), 'The help and settings screen of %s, with its controls' % E(a['name']), 'Its menu on the NABU: press TV/NABU while it runs'))
    facts = ''.join('<div><dt>%s</dt><dd>%s</dd></div>' % (t, E(a[k])) for k, t in (('opens', 'Opens'), ('roms', 'System ROMs')) if a.get(k))
    write(os.path.join(plug, a['id'], 'index.html'), page(a['name'] + ' for the NABU', '''<main class="wrap">
<p class="back"><a href="../../index.html#plugins">All plugins</a></p>
<section class="top">
<div>
<div class="title">%s<h1>%s</h1></div>
<p class="lead">%s</p>
<p>%s</p>
<p class="buttons"><a class="button" href="../%s" download>Download %s</a><a class="button second" href="%s/%s">Source code</a></p>
<p class="small">Version %s, %d KB. Put it in <code>nabu/plugins</code> on the SD card.</p>
</div>
%s
</section>
<dl class="facts">%s</dl>%s
</main>''' % (icon(a), E(a['name']), E(a['short']), E(a.get('more', '')), a['file'], a['file'], SRC, a['id'], E(a['ver']), a['size'], pic, facts,
               ('<p><a href="../../roms.html#%s">Its ROMs: names, hashes and where they go</a></p>' % a['id'] if a['id'] in ('adam', 'apple2e', 'astrocade', 'atari5200', 'c1p', 'channelf', 'h89', 'odyssey2', 'pmd85', 'studio2', 'trs80m2', 'atari8', 'c64', 'coco3', 'cpc', 'creativision', 'intv', 'lynx', 'ti99', 'vectrex', 'vic20', 'zx') else '<p><a href="../../roms.html#coleco">The ColecoVision\'s ROM: name, hash and where it goes</a></p>' if a['id'] == 'fujinet' else '') + ('<p><a href="../../games.html#%s">Where its games go</a></p>' % a['gamedir'] if a.get('gamedir') else '')), '../../', 'Plugins'))

FW = 'NabuZ80_0x10020000.bin'
top = os.path.normpath(os.path.join(NAPP, '..', '..', '..', '..'))
fw = os.path.join(top, 'firmware', FW)
ver = open(os.path.join(NAPP, '..', 'src', 'model', 'NabuZ80', 'version.txt')).read().strip()
fwtext = '<a href="%s#building">how to build and install it</a>.' % REPO
if os.path.exists(fw) and float(ver) >= 0.309:
    b = open(fw, 'rb').read()
    os.makedirs(os.path.join(out, 'firmware'), exist_ok=True)
    open(os.path.join(out, 'firmware', FW), 'wb').write(b)
    write(os.path.join(out, 'firmware', 'SHA256SUMS'), '%s  %s\n' % (hashlib.sha256(b).hexdigest(), FW))
    fwtext = ('<a href="firmware/%s" download>download version %s</a> (%d KB).' % (FW, ver, len(b) // 1024))
    CFG = 'config_NABU-Menu_NABU-PC.json'
    shutil.copyfile(os.path.join(NAPP, '..', 'esp32', 'config', CFG), os.path.join(out, 'firmware', CFG))
    write(os.path.join(out, 'firmware', 'index.html'), page('Installing the NABU-RP firmware', '''<main class="wrap guide">
<p class="back"><a href="../index.html#install">Back to Install</a></p>
<h1>Installing the firmware</h1>
<p class="lead">For a picoZ80 board in a NABU PC. You need a PC and the board's USB cable, and use the board's own web page. WiFi is not needed.</p>
<h2>1. Update the board the author's way</h2>
<p>New picoZ80 boards come with ESP32 firmware that works over USB only. Windows 11 no longer connects to the older versions of it, so first follow the author's own instructions:</p>
<ul>
<li><a href="https://eaw.app/picoz80-usermanual/#esp32-update-package">ESP32 update package, in the picoZ80 User Manual</a></li>
<li>The package itself, version 4.24: <a href="https://eaw.app/Downloads/tzpuPico/tzpuPico_esp32_update_v4.24.zip">zip</a> and <a href="https://eaw.app/Downloads/tzpuPico/tzpuPico_ESP32_update_Windows_guide_v4.24.pdf">Windows guide (PDF)</a></li>
</ul>
<p>You need version 4.24 or later. Go on when the board's web page opens on your PC at <code>http://192.168.7.1</code>.</p>
<h2>2. Send the NABU-RP firmware</h2>
<p class="buttons"><a class="button" href="%s" download>Download version %s</a></p>
<ol>
<li>Keep a copy of the SD card, with its <code>config.json</code>.</li>
<li>On the board's web page, choose <b>Firmware &gt; RP2350</b>.</li>
<li>Choose <code>%s</code> and partition 1. Leave all the tick boxes empty.</li>
<li>Send it. It takes a few minutes: leave the NABU on and the cable in until it is done.</li>
</ol>
<p>For a later version of NABU-RP, this is the only step.</p>
<h2>3. Set it up for the NABU</h2>
<p>This is needed once. It uses the board's own configuration editor.</p>
<ol>
<li>Choose <b>Config &gt; Editor</b>. It opens <code>config.json</code>.</li>
<li><b>If you have not changed the board's network settings:</b> <button type="button" class="copy" data-part="all">Copy the NABU configuration</button>, then select everything in the editor and paste over it.</li>
<li><b>If you have:</b> <button type="button" class="copy" data-part="rp2350">Copy it without the network part</button>, then select from the top of the file down to just before the line that starts with <code>"esp32":</code> and paste over that. Your network settings are in what is left. If there is no such line, use the first button.</li>
<li>Your WiFi name and password are not in this file: <a href="../wifi.html">the WiFi Manager keeps them</a>.</li>
<li>Press <b>Save</b>. The editor keeps the old file on the card as <code>config.json;1</code>, or the next free number.</li>
<li>Choose <b>Actions &gt; Reload RP2350 Config</b>. The NABU restarts with the NABU-RP menu.</li>
</ol>
<p class="small" id="copied" role="status"></p>
<p class="small">The configuration as a file: <a href="%s" download>%s</a>.</p>
<h2>4. Get the plugins</h2>
<p><b>Over USB:</b> upload everything in one file with the board's File Manager: <a href="../sdcard.html">how to do it, with pictures</a>.</p>
<p><b>With a card reader:</b> <a href="../NABU-RP-sdcard.zip" download>download everything in one zip</a> and extract it onto the card.</p>
<p><b>With WiFi:</b> <code>update.nap</code> gets them all from the NABU: <a href="../wifi.html">how to connect to WiFi, with pictures</a>. WiFi is optional. It needs the author's "WiFi + USB" firmware, which is in the same update package. The board is not radio certified, so read <a href="https://eaw.app/picoz80/#networking">the author's notes on networking</a> first.</p>
<p>Some plugins need ROMs of the real machine, which are not included: <a href="../roms.html">which ones, and where they go</a>. Your games go in the <code>nabu</code> folder: <a href="../games.html">which folder names to use</a>.</p>
<h2 id="sdcard">What the SD card needs</h2>
<p>The card must be FAT32. Cards up to 32 GB are the safest choice. For the NABU, only these matter:</p>
<table>
<tr><th><code>config.json</code></th><td>Required. The board's configuration.</td></tr>
<tr><th><code>webfs</code></th><td>Required. The board's web page. Leave the one that came with the board.</td></tr>
<tr><th><code>tmp</code></th><td>Required, for updates. The board makes it by itself if it is missing.</td></tr>
<tr><th><code>nabu</code></th><td>For NABU-RP: your programs and games, <code>update.nap</code>, and the <code>plugins</code> and <code>screensavers</code> folders.</td></tr>
</table>
<p>The other files that came on the card are not needed for the NABU:</p>
<table>
<tr><th><code>config</code></th><td>The files behind the board's Persona page. Without them that page cannot change the persona.</td></tr>
<tr><th><code>recovery</code></th><td>A spare copy of the web page's files, as old as the card. The board can put it back if <code>webfs</code> is damaged.</td></tr>
<tr><th><code>roms</code>, <code>dsk</code>, <code>qd</code>, <code>ram</code></th><td>ROMs and disks for the other computers the picoZ80 can work in.</td></tr>
<tr><th><code>*_version.txt</code></th><td>Only version numbers for the web page to show.</td></tr>
</table>
<p>Keep a copy of the whole card before you take anything away.</p>
<p class="small">To check the download: <a href="SHA256SUMS">its SHA-256</a>.</p>
</main>
<script>
(function () {
  var say = document.getElementById('copied'), text = fetch('CONFIG').then(function (r) { if (!r.ok) throw 0; return r.text(); });
  text.catch(function () {});
  document.querySelectorAll('.copy').forEach(function (b) {
    b.onclick = function () {
      text.then(function (t) {
        if (b.dataset.part === 'rp2350') t = t.slice(0, t.search(/"esp32"\\s*:/));
        return navigator.clipboard.writeText(t);
      }).then(function () { say.textContent = 'Copied. Paste it in the editor with Ctrl+V.'; b.textContent = 'Copied'; },
              function () { say.textContent = 'That did not work in this browser. Open the file below and copy from it.'; });
    };
  });
})();
</script>'''.replace('CONFIG', CFG) % (FW, ver, FW, CFG, CFG), '../', 'Install'))

# How to get all of it onto the card with the board's own File Manager. The pictures (fm-*.png) are its page.
def shot(n, alt):
    shutil.copyfile(os.path.join(HERE, n + '.png'), os.path.join(out, 'img', n + '.png'))
    return '<img class="shot" src="img/%s.png" width="%d" height="%d" alt="%s">' % ((n,) + pngsize(os.path.join(HERE, n + '.png')) + (E(alt),))
def fm(n, alt):
    return shot('fm-' + n, alt)
write(os.path.join(out, 'sdcard.html'), page('Filling the SD card: NABU-RP', '''<main class="wrap guide">
<p class="back"><a href="index.html#install">Back to Install</a></p>
<h1>Filling the SD card from your PC</h1>
<p class="lead">One upload puts all of NABU-RP on the SD card: %s. The card stays in the board, and it works over USB or WiFi.</p>
<p class="buttons"><a class="button" href="%s" download>Download the .tar (%.1f MB)</a></p>
<p>Do not unpack it: the board does that. The board needs the <a href="firmware/index.html">NABU-RP firmware</a> to use what is in it.</p>
<h2>1. Open the File Manager</h2>
<p>Turn the NABU on. On your PC, open the board's web page: <code>http://192.168.7.1</code> over USB, or the board's own address if it is <a href="wifi.html">on your WiFi</a>. Choose <b>File Manager</b> on the left.</p>
%s
<h2>2. Upload the .tar</h2>
%s
<ol>
<li>Check that this line says only <code>/sdcard</code>. If a folder comes after it, click <b>/sdcard</b> to go back to the top of the card.</li>
<li>Press <b>Select File</b> and choose <code>%s</code>. Its name appears in the box on the left.</li>
<li>Press the round button with the arrow, <b>Upload</b>.</li>
</ol>
<p>The name in the box cannot have a space. If your browser saved the file as <code>NABU-RP-sdcard (1).tar</code>, change the name in the box to <code>%s</code>.</p>
<h2>3. Wait until it is unpacked</h2>
<p>A green bar shows the upload. Then it turns orange while the board unpacks the file:</p>
%s
<p>Leave the NABU on and this page open until it says <b>Unpacked successfully!</b> The page then loads again by itself.</p>
<h2>4. Check it</h2>
<p>There is now a <code>nabu</code> folder on the card, with the <code>plugins</code> and <code>screensavers</code> folders in it. The board has deleted the .tar itself.</p>
%s
<p>Restart the NABU. The boot menu then opens each plugin's files by itself.</p>
<p>If the card had a <code>nabu</code> folder already, your games, settings and other files in it stay. Files of the same name are replaced, so this is also a way to update everything.</p>
<h2 id="games">Uploading games and ROMs</h2>
<p>Click <b>nabu</b>, then the machine's folder, for example <b>nes</b>. The line at the top shows where you are, and the upload goes there. Then use <b>Select File</b> and <b>Upload</b> as above.</p>
%s
<ul>
<li><a href="games.html">Which folder is for which games</a>, and <a href="roms.html">where system ROMs go</a>.</li>
<li>It takes one file at a time, up to 512 MB. If the name has spaces, change them in the box, for example to <code>My_Game.nes</code>.</li>
<li>To make a folder, type its name in the box and press the round button with the folder, next to Upload.</li>
<li>A <code>.zip</code> stays as it is. A <code>.tar</code> or <code>.gz</code> is unpacked.</li>
</ul>
<h3>Many games at once</h3>
<p>Put them in one .tar. On Windows 10 or 11, open a terminal in the folder that has your <code>nes</code> folder in it, and type:</p>
<pre>tar --format=ustar -cf nes.tar nes</pre>
<p>Upload <code>nes.tar</code> while the File Manager shows <code>/sdcard/nabu</code>. Names in the .tar can have spaces. The card needs room for the .tar and for what is in it.</p>
<h2>If it does not work</h2>
<table>
<tr><th>"File path on server cannot have spaces!"</th><td>Take the spaces out of the name in the box.</td></tr>
<tr><th>"Upload failed", or an error number</th><td>Look at how much room the card has. Then load the page again and upload the file once more.</td></tr>
<tr><th>The new folders are in the wrong place</th><td>The File Manager was in another folder. Go to <code>/sdcard</code> and upload it again. You can delete the wrong copy with its bin button: look twice, as that cannot be undone.</td></tr>
</table>
<p><b>Backup SD</b>, at the top right of the file list, downloads the whole card as one file. That is worth doing before you change much.</p>
<p>With a card reader you do not need any of this: <a href="%s" download>download the .zip</a> and extract it onto the card.</p>
<p class="small">The File Manager is part of the picoZ80's own web page, by Philip Smart.</p>
</main>''' % (ztip, TAR, tsize, fm('open', 'The File Manager, marked in the menu on the left'),
              fm('upload', 'The top of the file list: 1 the line /sdcard, 2 Select File, 3 the Upload button'), TAR, TAR,
              fm('unpack', 'An orange bar: Unpacking archive on device, please wait'), fm('done', 'The file list with the new nabu and NABU-RP licences folders'),
              fm('game', 'The folder /sdcard/nabu/nes with MyGame.nes chosen'), ZIP), '', 'Install'))

# How to put the board on the WiFi, with its own WiFi Manager. The pictures (wm-*.png) are its page, with an invented network.
write(os.path.join(out, 'wifi.html'), page('Connecting to WiFi: NABU-RP', '''<main class="wrap guide">
<p class="back"><a href="index.html#install">Back to Install</a></p>
<h1>Connecting the picoZ80 to your WiFi</h1>
<h2>WiFi or HCCA?</h2>
<p>The NABU's own software does not use this WiFi. It uses the HCCA port, the network connector on the back of the NABU, with a NABU network adapter, usually a program on a PC:</p>
<table>
<tr><th><b>HCCA</b></th><td><b>Network</b> in the boot menu, which starts the NABU from the adapter, <b>Network files</b>, and NABU programs that go online, such as Cloud CP/M.</td></tr>
<tr><th><b>WiFi</b></th><td>Everything else: online games in the emulators, <code>update.nap</code>, <code>web.nap</code>, and the board's web page.</td></tr>
</table>
<p>So keep the HCCA cable if you use NABU network software: WiFi does not replace it. <code>update.nap</code> and <code>web.nap</code> can also work over HCCA.</p>
<h2>What you need</h2>
<ul>
<li>A 2.4 GHz WiFi network with WPA2 security. The board cannot use 5 GHz.</li>
<li>A network name (SSID) and password made only of the letters A to Z, digits, and these: <code>- _ . ! ~ * ' ( )</code>. The board's page stores a space or any other sign wrongly, and then it cannot connect. If yours has one, use your router's guest network with a simple name and password.</li>
<li>The board's USB cable, and a PC on which the board's web page opens. If it does not, start with <a href="firmware/index.html">installing the firmware</a>.</li>
</ul>
<h2>1. Open the WiFi Manager</h2>
<p>Turn the NABU on and leave it in the boot menu. On your PC, open <code>http://192.168.7.1</code>. On the left, choose <b>Settings</b>, then <b>WiFi Manager</b>.</p>
%s
<h2>2. Type in your network</h2>
<p>Under <b>Configure WiFi</b>:</p>
%s
<ol>
<li>Choose <b>Client</b>. The board then joins your network, instead of making one of its own.</li>
<li><b>SSID:</b> the name of your WiFi network. Capital and small letters matter.</li>
<li><b>Password:</b> the password of your WiFi. The page shows it as you type.</li>
<li><b>DHCP Mode:</b> choose <b>Enabled</b>, so that your router gives the board its address. Leave TX Power at 0.</li>
<li>Press <b>Save</b>.</li>
</ol>
<p>This green line says that it is saved:</p>
%s
<h2>3. Restart</h2>
<p>Turn the NABU PC off and on again.</p>
<h2>4. Check it</h2>
<p>Wait about half a minute, then open the WiFi Manager again, still over USB. At the top is now your network's name, and the address that your router gave the board after <b>IP (assigned)</b>:</p>
%s
<p>From now on the board's web page also opens at that address, here <code>http://192.168.1.50</code>, from any computer or phone on your WiFi. Your router can give it another address later: look here again, or set a fixed one for it in the router.</p>
<p><b>RSSI</b> is the signal. Nearer to 0 is better: -50 is strong, -80 is weak.</p>
<h2>5. Use it</h2>
<p>Choose <code>update.nap</code> in the NABU's boot menu. It gets the plugins and screensavers from this website.</p>
<h2>If it does not work</h2>
<table>
<tr><th>IP (assigned) stays empty</th><td>The board has not joined. Type the name and password again, and check them for spaces and signs that the board cannot store. Make sure that the network is 2.4 GHz, and that the router allows WPA2: some are set to WPA3 only.</td></tr>
<tr><th>The name or password now has a + or % in it</th><td>It had a space or sign that the page stores wrongly. Use another network name or password, such as a guest network's.</td></tr>
<tr><th>RSSI is -80 or lower, or it comes and goes</th><td>The signal is weak. Move the NABU or the router.</td></tr>
<tr><th>A WiFi network called pZ80 appears</th><td>That is the board: it is still set to Access Point. Do step 2 again, with <b>Client</b>.</td></tr>
<tr><th>Your WiFi in config.json does nothing</th><td>The board does not use the name and password there. The WiFi Manager keeps its own.</td></tr>
</table>
<h2>Without a USB cable</h2>
<p>A board that has the WiFi firmware but no network yet makes a WiFi network of its own. On a phone or PC, join <code>pZ80</code> with the password <code>pZ80pZ80</code>, and open <code>http://192.168.4.1</code>. Then go on from step 1. That network is gone after step 3, so look up the board's new address in your router. Everybody can read this password here, so do not leave the board like that.</p>
<p class="small">The WiFi Manager is part of the picoZ80's own web page, by Philip Smart. The network in the pictures is an example.</p>
</main>'''.replace('% in it', '%% in it') % (shot('wm-open', 'The WiFi Manager, marked in the menu on the left'),
      shot('wm-form', 'Configure WiFi: 1 Client, 2 SSID, 3 Password, 4 DHCP Mode Enabled, 5 the Save button'),
      shot('wm-saved', "Data values accepted. Press 'Reboot' to initiate network connection with the new configuration."),
      shot('wm-connected', 'WiFi Configuration with the network name, the signal and the assigned address')), '', 'Install'))

tree = 'nabu\n  plugins\n' + ''.join('    %s\n%s' % (k, ''.join('      %s\n' % f[0] for f in fs)) for _, k, _, fs in sorted(ROMS, key=lambda r: r[1]))
gamerows = ''.join('<tr id="%s"><th>%s</th><td><code>nabu/%s</code></td><td>%s</td><td>%s</td><td>%s</td></tr>\n' % (
    E(ns[0]), E(n), E(ns[0]), ', '.join('<code>%s</code>' % E(k) for k in ns[1:]) or '-', E(a) or '-', E(o)) for n, ns, a, o in GAMES)
write(os.path.join(out, 'games.html'), page('Where games go: NABU-RP', '''<main class="wrap guide">
<p><a href="index.html#install">Back to Install</a></p>
<h1>Where games go</h1>
<p class="lead">No games are included: use your own. Put them anywhere in the <code>nabu</code> folder of the SD card. Many are known by their ending, but a <code>.bin</code> or a <code>.rom</code> needs a folder whose name says what machine it is for.</p>
<h2>Folders with a name that counts</h2>
<p><a href="NABU-RP-sdcard.zip" download>The zip for the SD card</a> has a folder of the first name for each machine, with a <code>readme.txt</code>. Any of the other names works too. Upper and lower case do not matter, but spaces and dashes do: <code>atari2600</code> and <code>atari 2600</code> both work, <code>atari_2600</code> does not.</p>
<div class="wide"><table class="roms">
<tr><th>Machine</th><th>Folder</th><th>Or</th><th>Anywhere</th><th>Only in its folder</th></tr>
%s</table></div>
<p>The folder can be inside another, for example <code>nabu/games/nes</code>, and have folders of its own. A <code>.zip</code> with one game in it works as that game would.</p>
<p class="small">Names with a space, and <code>.bin</code> or <code>.rom</code> files for the NES, Game Boy, PC Engine and SNES, need version 0.5 or later of those plugins and of the Atari 2600's.</p>
<h2>Anywhere</h2>
<p>These are known by their files, in any folder:</p>
<table>
%s</table>
<p>Some machines also need their own system ROMs: <a href="roms.html">which ones, and where they go</a>.</p>
</main>''' % (gamerows, ''.join('<tr><th>%s</th><td>%s</td></tr>\n' % (E(n), E(f)) for n, f in ANYWHERE)), '', 'Install'))

write(os.path.join(out, 'roms.html'), page('System ROMs for NABU-RP', '''<main class="wrap guide">
<p><a href="index.html#install">Back to Install</a></p>
<h1>System ROMs</h1>
<p class="lead">Seven machines use ROMs from the real thing. They are not included: use your own. Everything else runs without any.</p>
<h2>Where they go</h2>
<p>Each machine has its own folder in <code>nabu/plugins</code> on the SD card. <a href="NABU-RP-sdcard.zip" download>The zip for the SD card</a> has these folders, with a <code>readme.txt</code> in each. Without it, make the ones you need. Upper and lower case do not matter.</p>
<pre>%s</pre>
<p>You only need the folders of the machines you use. The older places still work: the <code>nabu</code> folder or the top of the card, and for the C64 and the TI-99/4A also next to the games.</p>
<p class="small">The <code>coleco</code> and <code>msx</code> folders need firmware 0.313 or later. The <code>c64</code>, <code>ti99</code> and <code>vectrex</code> folders need version 0.5 or later of those plugins.</p>
<h2>Names, sizes and hashes</h2>
<p>These are the files NABU-RP was tested with, in the MAME emulator. The names must be as they are here. A file with another hash may work too, if it has the right size: it can be another version of the same ROM.</p>
%s<h2>Check your files</h2>
<p>On Windows, in PowerShell, this shows the SHA-1 of every file in a folder:</p>
<pre>Get-FileHash -Algorithm SHA1 *.* | Format-List Path, Hash</pre>
<p>On Linux use <code>sha1sum *</code>, and on a Mac <code>shasum *</code>.</p>
<h2>Arcade games</h2>
<p>Asteroids, Galaga, Gauntlet, Ghosts'n Goblins and Ms. Pac-Man are whole games, not system ROMs. Put MAME's <code>asteroid.zip</code>, <code>galaga.zip</code>, <code>gauntlet.zip</code>, <code>gng.zip</code>, <code>mspacman.zip</code> or <code>pacman.zip</code> with your games, for example in <code>nabu/arcade</code>, and start it from the menu.</p>
</main>''' % (tree, ''.join('<h3 id="%s">%s: <code>nabu/plugins/%s</code></h3>\n%s<div class="wide"><table class="roms">\n<tr><th>File</th><th>Bytes</th><th>What it is</th><th>SHA-1</th></tr>\n%s</table></div>\n' % (
    k, E(n), k, '<p>%s</p>\n' % t if t else '', ''.join('<tr><td><code>%s</code></td><td>%s</td><td>%s</td><td><code>%s</code></td></tr>\n' % (f, format(b, ','), E(w), h) for f, b, h, w in fs)) for n, k, t, fs in ROMS)), '', 'Install'))

cards = ''.join('''<li data-type="%s" data-text="%s"><a href="plugins/%s/index.html">%s<h3>%s</h3><p>%s</p><p class="meta"><span class="t-%s">%s</span><span>%s</span></p></a></li>
''' % (a['type'], E((a['name'] + ' ' + a['short'] + ' ' + a['id'] + ' ' + a.get('opens', '')).lower()), a['id'], icon(a), E(a['name']), E(a['short']),
       a['type'].lower(), a['type'], E(a['ver'])) for a in all_)
count = {t: sum(a['type'] == t for a in all_) for t in TYPES}
chips = '<button type="button" aria-pressed="true" data-type="">All <i>%d</i></button>' % len(all_) + ''.join(
    '<button type="button" aria-pressed="false" data-type="%s">%s <i>%d</i></button>' % (t, t, count[t]) for t in TYPES if count[t])
write(os.path.join(out, 'index.html'), page('NABU-RP: plugins for the NABU PC', '''<main>
<section class="hero"><div class="wrap top">
<div>
<h1>The <a href="https://eaw.app/picoz80/">picoZ80</a> with NABU-RP firmware adds SD and RAM expansion to NABU PC but it can also do so much more.</h1>
<p class="lead">The RP in NABU-RP has a triple meaning:</p>
<ol class="rp">
<li>Raspberry Pi (RP2350B)</li>
<li>Roleplay (it can play the role of other systems)</li>
<li>BURP!</li>
</ol>
<p class="buttons"><a class="button" href="#plugins">See the plugins</a><a class="button second" href="NABU-RP-sdcard.zip" download>Download them all</a></p>
</div>
%s
</div></section>
<section class="wrap" id="plugins">
<h2>Plugins</h2>
<p><b>Online games:</b> with the picoZ80 <a href="wifi.html">on your WiFi</a>, FujiNet's games can be played in the <a href="plugins/fujinet/index.html">MSX, ColecoVision and Master System</a>, and from the menu (TV/NABU) of the Adam, Apple IIe, Arcadia 2001, Atari 2600, 5200, 7800, 800XL and Lynx, Astrocade, Channel F, Commodore 64, CoCo 3, Heathkit H89, Intellivision, NES, Odyssey 2, Ohio Scientific C1P, PC, PMD 85, Studio II, TRS-80 Model II and ZX Spectrum. A FujiNet is not needed.</p>
<div class="find" hidden><div class="chips" role="group" aria-label="Type">%s</div>
<label>Search <input type="search" id="q" autocomplete="off"></label></div>
<p class="small" id="none" role="status"></p>
<ul class="cards">
%s</ul>
</section>
%s%s<section class="band" id="install"><div class="wrap">
<h2>Install</h2>
<ol class="steps">
<li><h3>Put NABU-RP on the board</h3><p>Over USB, from your PC: <a href="firmware/index.html">how to install it</a>. Then put <a href="update.nap" download>update.nap</a> in the SD card's <code>nabu</code> folder.</p></li>
<li><h3>Run update.nap on the NABU</h3><p>If the picoZ80 is <a href="wifi.html">on your WiFi</a>, choose update.nap in the boot menu. It lists the plugins here and what is on your card.</p></li>
<li><h3>Get them all</h3><p>Choose "Get all new and updated". Run it again whenever you want the latest.</p></li>
</ol>
<p>No WiFi, or rather do it by hand? Upload one file with the board's File Manager, over USB: <a href="sdcard.html">how to do it, with pictures</a>. Or, with a card reader, <a href="NABU-RP-sdcard.zip" download>download the zip</a> (%.1f MB) and extract it onto the SD card. Both have %s, in their folders, a folder for each machine's games and one for its system ROMs. Or take one plugin from its page and put it in <code>nabu/plugins</code>. The boot menu then opens that plugin's files by itself.</p>
<p>Your games go in the <code>nabu</code> folder: <a href="games.html">which folder names to use</a>. Some machines need their own ROMs, which are not included: <a href="roms.html">which ones, and where they go</a>.</p>
<p>The plugins need the NABU-RP firmware: %s</p>
<p>There are now more than 32 plugins, and firmware older than 0.332 uses only 32 of them. Update the firmware first, or leave out the ones you do not want.</p>
</div></section>
<section class="wrap" id="make">
<h2>Make your own</h2>
<p>A <code>.nap</code> is a program for the board's own processor, an ARM Cortex-M33. It can use the NABU's VDP, PSG,
keyboard and joysticks. It also has one of the RP2350B's two cores to itself, and the SD card and WiFi through the ESP32.</p>
<p class="buttons"><a class="button" href="%s/README.md">Read the guide</a><a class="button second" href="%s/hello/hello.c">See the smallest one</a></p>
</section>
</main>
<script>
(function () {
  var type = '', q = document.getElementById('q'), none = document.getElementById('none');
  var chips = document.querySelectorAll('.chips button'), cards = document.querySelectorAll('.cards li');
  document.querySelector('.find').hidden = false;
  function show() {
    var words = q.value.toLowerCase().split(/\\s+/), n = 0;
    cards.forEach(function (c) {
      var on = (!type || c.dataset.type === type) && words.every(function (w) { return c.dataset.text.indexOf(w) >= 0; });
      c.hidden = !on;
      n += on;
    });
    none.textContent = n ? '' : 'No plugin matches that.';
  }
  chips.forEach(function (b) {
    b.onclick = function () {
      type = b.dataset.type;
      chips.forEach(function (o) { o.setAttribute('aria-pressed', o === b); });
      show();
    };
  });
  q.oninput = show;
})();
</script>''' % ('''<figure class="crt"><img src="img/menu-main.png" width="480" height="400" alt="The NABU-RP boot menu on the NABU">
<figcaption>The boot menu: your favourites, the SD card, the network, the motherboard\'s ROM and the settings</figcaption></figure>''' if os.path.exists(main) else '', chips, cards, menusec, saversec, zsize, ztip, fwtext,
               SRC.replace('/tree/', '/blob/'), SRC.replace('/tree/', '/blob/')), ''))
print('%d plugins in %s' % (len(lines), plug))
print('%d screensavers in %s' % (nsav, sav))
