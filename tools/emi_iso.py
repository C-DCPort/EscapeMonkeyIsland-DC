#!/usr/bin/env python3
"""Inventaire et extraction des CD d'Escape from Monkey Island (images .iso 2048 o/secteur ou .bin 2352 o).

  emi_iso.py list    cd1.iso [cd2.iso ...]            -> tableau (taille, chemin) + emi_inventaire.csv
  emi_iso.py extract dossier_sortie cd1.iso cd2.iso   -> copie tout dans UN dossier (CD2 par-dessus CD1)

Noms longs : le repertoire Joliet est utilise s'il existe (voiceAll.m4b, FullMonkeyMap.imt...), sinon ISO 9660 simple.
Les deux fichiers FullMonkeyMap.imt (un par CD) sont ranges sous Textures/FullMonkeyMap1.imt et FullMonkeyMap2.imt,
comme le demande ScummVM ; voiceAll.m4b n'est pris que sur le CD1.
"""
import csv, hashlib, os, struct, sys

class Img:
    def __init__(self, path):
        self.f = open(path, 'rb')
        self.path = path
        self.f.seek(16 * 2048); h = self.f.read(8)
        if h[1:6] == b'CD001': self.sec, self.off = 2048, 0
        else:
            self.f.seek(16 * 2352 + 16); h = self.f.read(8)
            if h[1:6] == b'CD001': self.sec, self.off = 2352, 16
            else:
                self.f.seek(16 * 2352 + 24); h = self.f.read(8)
                if h[1:6] == b'CD001': self.sec, self.off = 2352, 24
                else: raise SystemExit(f'{path} : pas une image ISO 9660')
    def block(self, lba):
        self.f.seek(lba * self.sec + self.off); return self.f.read(2048)
    def extent(self, lba, size):
        out = bytearray()
        for i in range((size + 2047) // 2048): out += self.block(lba + i)
        return bytes(out[:size])

def volume_roots(img):
    """[(joliet?, lba, size)] : Joliet d'abord."""
    roots = []; lba = 16
    while True:
        d = img.block(lba)
        if d[1:6] != b'CD001' or d[0] == 255: break
        if d[0] in (1, 2):
            r = d[156:190]
            esc = d[88:91]
            roots.append((d[0] == 2 and esc in (b'%/@', b'%/C', b'%/E'),
                          struct.unpack_from('<I', r, 2)[0], struct.unpack_from('<I', r, 10)[0]))
        lba += 1
    roots.sort(key=lambda r: not r[0])
    return roots

def walk(img, joliet, lba, size, path, out):
    buf = img.extent(lba, size); pos = 0
    while pos < len(buf):
        ln = buf[pos]
        if ln == 0: pos = (pos // 2048 + 1) * 2048; continue
        rec = buf[pos:pos + ln]; pos += ln
        nlen = rec[32]; raw = rec[33:33 + nlen]
        if raw in (b'\x00', b'\x01'): continue
        name = raw.decode('utf-16-be', 'replace') if joliet else raw.decode('ascii', 'replace')
        name = name.split(';')[0]
        elba = struct.unpack_from('<I', rec, 2)[0]; esize = struct.unpack_from('<I', rec, 10)[0]
        full = (path + '/' + name) if path else name
        if rec[25] & 2: walk(img, joliet, elba, esize, full, out)
        else: out.append((full, elba, esize))

def files(img):
    j, lba, size = volume_roots(img)[0]
    out = []; walk(img, j, lba, size, '', out); return out

def main():
    if len(sys.argv) < 3: raise SystemExit(__doc__)
    cmd = sys.argv[1]
    if cmd == 'list':
        rows = []
        for n, p in enumerate(sys.argv[2:], 1):
            img = Img(p)
            for name, lba, size in files(img): rows.append((n, name, size))
        tot = {}
        for n, name, size in rows:
            print(f'CD{n} {size:>12,d}  {name}'); tot[n] = tot.get(n, 0) + size
        for n, t in tot.items(): print(f'CD{n} total : {t/1048576:.1f} Mo')
        with open('emi_inventaire.csv', 'w', newline='') as c:
            w = csv.writer(c); w.writerow(['cd', 'chemin', 'taille']); w.writerows(rows)
        print('ecrit : emi_inventaire.csv')
    elif cmd == 'extract':
        outdir = sys.argv[2]
        for n, p in enumerate(sys.argv[3:], 1):
            img = Img(p)
            for name, lba, size in files(img):
                low = name.lower()
                if low.endswith('fullmonkeymap.imt'):
                    name = os.path.join(os.path.dirname(name), f'FullMonkeyMap{n}.imt')
                elif low.endswith('voiceall.m4b') and n > 1:
                    continue
                dst = os.path.join(outdir, name)
                os.makedirs(os.path.dirname(dst) or outdir, exist_ok=True)
                with open(dst, 'wb') as o:
                    left = size
                    for i in range((size + 2047) // 2048):
                        b = img.block(lba + i); o.write(b[:min(left, 2048)]); left -= 2048
                print(f'CD{n} {size:>12,d}  {name}')
    else: raise SystemExit(__doc__)

if __name__ == '__main__': main()
