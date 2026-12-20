#!/usr/bin/env python3
"""Convertit un maillage .meshb de la version PS2 d'EMI au format PC : les index des faces y sont en 32 bits (lus en
16 bits par le moteur pour le PC, voir EMIMeshFace::loadFace), le reste est identique.

  python3 tools/emi_ps2mesh.py entree.meshb sortie.meshb
"""
import struct, sys


class R:
    def __init__(self, d): self.d, self.p = d, 0
    def take(self, n):
        b = self.d[self.p:self.p + n]
        if len(b) != n: raise SystemExit('maillage tronque')
        self.p += n
        return b
    def u32(self): return struct.unpack('<I', self.take(4))[0]
    def lastr(self): n = self.u32(); return self.take(n)


def convert(d):
    r, out = R(d), bytearray()
    def copy(n): out.extend(r.take(n))
    def copy_u32():
        v = r.u32(); out.extend(struct.pack('<I', v)); return v
    def copy_str():
        n = copy_u32(); copy(n)
    copy_str()                      # nom
    copy(4 + 12 + 12 + 12)          # rayon, centre, deux boites
    copy_u32(); copy_u32()          # numTexSets, setType
    nt = copy_u32()
    for _ in range(nt):
        copy_str(); copy(4)         # texture, drapeaux
    typ = copy_u32()
    if typ not in (3, 18, 19): raise SystemExit('type de maillage inconnu %d' % typ)
    nv = copy_u32()
    copy(nv * 12)                   # sommets
    if typ != 18: copy(nv * 12)     # normales
    copy(nv * 4)                    # couleurs
    if typ != 3: copy(nv * 8)       # coordonnees de texture
    if r.p >= len(d): return bytes(out)
    nf = copy_u32()
    for _ in range(nf):
        copy(4)                     # drapeaux
        if copy_u32(): copy(4)      # texture
        n = copy_u32()              # nombre d'index (3 par triangle)
        for _ in range(n):
            v = r.u32()
            if v > 0xffff: raise SystemExit('index %d trop grand pour le format PC' % v)
            out.extend(struct.pack('<H', v))
    out.extend(d[r.p:])             # os eventuels : identiques
    return bytes(out)


if __name__ == '__main__':
    if len(sys.argv) != 3: raise SystemExit(__doc__)
    d = open(sys.argv[1], 'rb').read()
    o = convert(d)
    open(sys.argv[2], 'wb').write(o)
    print('%s : %d -> %d octets' % (sys.argv[2], len(d), len(o)))
