# mkroots.py - makes webroots.h, the roots the web browser trusts (napp_tls.inl: NN_ROOTS), from a list of certificates:
#   mkroots.py <ca-bundle.crt> webroots.h [name ...]        only the roots of these names (napp/fujiroots.h: its first line)
# The list is Mozilla's, for servers: the one with Git for Windows (usr/ssl/certs/ca-bundle.crt) or curl's cacert.pem.
# RSA roots, and EC ones on the curves BearSSL is given here. Those out of date are left out.
# Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
import base64, re, sys, time

def tlv(d, at):                                             # A DER item: its tag, where its value starts, where it ends.
    n, at0 = d[at + 1], at + 2
    if n & 0x80:
        k = n & 0x7F
        n, at0 = int.from_bytes(d[at0:at0 + k], 'big'), at0 + k
    return d[at], at0, at0 + n

def items(d, at, end):
    out = []
    while at < end:
        t, a, e = tlv(d, at)
        out.append((t, at, a, e))
        at = e
    return out

CURVE = {'2a8648ce3d030107': (23, 'secp256r1'), '2b81040022': (24, 'secp384r1'), '2b81040023': (25, 'secp521r1')}
src = open(sys.argv[1], encoding='utf8').read()
now, out, names, seen = time.strftime('%Y%m%d'), [], [], set()
for b in re.findall(r'-----BEGIN CERTIFICATE-----(.*?)-----END CERTIFICATE-----', src, re.S):
    d = base64.b64decode(''.join(b.split()))
    _, a, e = tlv(d, 0)
    _, a, e = tlv(d, a)
    f = items(d, a, e)
    if f[0][0] == 0xA0:
        f = f[1:]
    serial, alg, issuer, valid, subject, spki = f[:6]
    t, _, va, ve = items(d, valid[2], valid[3])[1]
    until = d[va:ve].decode()
    until = until[:8] if t == 0x18 else ('20' if until[:2] < '50' else '19') + until[:6]
    dn = d[subject[1]:subject[3]]
    key = d[spki[1]:spki[3]]
    if until < now or (dn, key) in seen:
        continue
    seen.add((dn, key))
    al, bits = items(d, spki[2], spki[3])
    oid = [d[x[2]:x[3]].hex() for x in items(d, al[2], al[3])]
    k = d[bits[2] + 1:bits[3]]
    if oid[0] == '2a864886f70d010101':
        _, ka, ke = tlv(k, 0)
        n, x = [k[i[2]:i[3]].lstrip(b'\0') for i in items(k, ka, ke)]
        out.append((dn, 'RSA', n, x))
    elif oid[0] == '2a8648ce3d0201' and oid[1] in CURVE:
        out.append((dn, 'EC', k, CURVE[oid[1]][0]))
    else:
        continue
    text = [d[v[2]:v[3]].decode('utf8', 'replace') for s in items(d, subject[2], subject[3]) for av in items(d, s[2], s[3])
            for o, v in [items(d, av[2], av[3])] if d[o[2]:o[3]].hex() in ('550403', '55040b', '55040a')]
    name = text[-1].encode('ascii', 'replace').decode()
    if sys.argv[3:] and name not in sys.argv[3:]:
        out.pop()
        continue
    names.append(name)

def arr(name, b):
    s = ['static const unsigned char %s[] = {' % name]
    for i in range(0, len(b), 24):
        s.append('    ' + ' '.join('0x%02X,' % v for v in b[i:i + 24]))
    return '\n'.join(s + ['};'])

o = ['// webroots.h - the %d roots the web browser trusts: Mozilla\'s list for servers. Made by mkroots.py.' % len(out)]
if sys.argv[3:]:
    o = ['// %s - the %d roots a FujiNet program trusts (napp_fuji.inl). Made by web/mkroots.py with these names, of Mozilla\'s list:' % (re.split(r'[\\/]', sys.argv[2])[-1], len(out))]
o += ['//   ' + n for n in names]
for i, r in enumerate(out):
    o.append(arr('TA%d_DN' % i, r[0]))
    o.append(arr('TA%d_K' % i, r[2]))
    if r[1] == 'RSA':
        o.append(arr('TA%d_E' % i, r[3]))
o.append('static const br_x509_trust_anchor TAs[%d] = {' % len(out))
for i, r in enumerate(out):
    k = ('{ BR_KEYTYPE_RSA, { .rsa = { (unsigned char *)TA%d_K, sizeof(TA%d_K), (unsigned char *)TA%d_E, sizeof(TA%d_E) } } }' % (i, i, i, i) if r[1] == 'RSA' else
         '{ BR_KEYTYPE_EC, { .ec = { %d, (unsigned char *)TA%d_K, sizeof(TA%d_K) } } }' % (r[3], i, i))
    o.append('    { { (unsigned char *)TA%d_DN, sizeof(TA%d_DN) }, BR_X509_TA_CA, %s },' % (i, i, k))
o += ['};', '#define TAs_NUM   %d' % len(out), '']
open(sys.argv[2], 'w', encoding='utf8', newline='').write('\n'.join(o))
print(len(out), 'roots,', sum(len(r[0]) + len(r[2]) + 40 for r in out), 'bytes')
