# mknet.py - the Network files program (napp/net, built by build.sh) as C for the firmware: NabuNetNap.h.
import os
here = os.path.dirname(os.path.abspath(__file__))
d = open(os.path.join(here, 'build', 'net', 'net.nap'), 'rb').read()
out = os.path.join(here, '..', 'src', 'include', 'drivers', 'NABU', 'NabuNetNap.h')
with open(out, 'w', newline='\n') as f:
    f.write('// Made by napp/mknet.py from napp/net/net.c (build.sh net): do not edit.\n')
    f.write('static const uint8_t nabuNetNap[%d] = {\n' % len(d))
    for i in range(0, len(d), 24):
        f.write(','.join(str(b) for b in d[i:i + 24]) + ',\n')
    f.write('};\n')
print('NabuNetNap.h: %d bytes' % len(d))
