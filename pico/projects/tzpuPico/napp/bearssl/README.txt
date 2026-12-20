BearSSL 0.6 (https://www.bearssl.org, Thomas Pornin; LICENSE.txt, MIT): the files napp_tls.inl needs, not changed, all
in one folder. bearssl-0.6.tar.gz's SHA-256: 6705bba1714961b41a728dfc5debbe348d2966c117649392f8c8139efc83ff14

napp_roots.h is ours: the roots whose certificates are trusted. To make it again (say GitHub's leads to another one):
build BearSSL's tool, put the roots' certificates in roots.pem, then "brssl ta roots.pem".
