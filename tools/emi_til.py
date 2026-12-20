#!/usr/bin/env python3
"""Décors (.til) et textures (.tga) d'archives .m4b d'EMI : profondeur de couleur, nombre de tuiles, tailles.

  emi_til.py fichier.m4b [autre.m4b ...]   -> emi_til.csv (une ligne par .til) + résumé à l'écran

.til : format de engines/grim/bitmap.cpp (BitmapData::loadTile) ; .tga : en-tête de 18 octets.
"""
import collections, csv, os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from emi_m4b import entries, read_member

def til_info(b):
    ident, bmoff, ncoords, nlayers, nverts = struct.unpack_from('<5I', b, 0)
    pos = 20 + 16 + ncoords * 16 + nlayers * 8 + nverts * 12 + 16
    nimg, = struct.unpack_from('<I', b, pos); pos += 4 + 16
    bpp, = struct.unpack_from('<I', b, pos)
    w = h = 0
    if bmoff + 136 <= len(b): w, h = struct.unpack_from('<II', b, bmoff + 128)
    return ncoords, nlayers, nverts, nimg, bpp, w, h

def main():
    if len(sys.argv) < 2: raise SystemExit(__doc__)
    rows = []; tga = collections.defaultdict(lambda: [0, 0]); til = collections.defaultdict(lambda: [0, 0, 0])
    for p in sys.argv[1:]:
        base = os.path.basename(p)
        with open(p, 'rb') as f:
            for name, off, size in entries(p):
                ext = os.path.splitext(name)[1].lower()
                if ext == '.til':
                    b = read_member(f, off, size)
                    try: nc, nl, nv, ni, bpp, w, h = til_info(b)
                    except Exception as e: print('til illisible', name, e); continue
                    rows.append((base, name, size, nc, nl, nv, ni, bpp, w, h))
                    t = til[(base, bpp)]; t[0] += 1; t[1] += ni; t[2] += len(b)
                elif ext == '.tga':
                    full = read_member(f, off, size); b = full[:18]; usize_tga = len(full)
                    if len(b) < 18: continue
                    imgtype = b[2]; w, h = struct.unpack_from('<HH', b, 12); bpp = b[16]
                    t = tga[(base, imgtype, bpp, w, h)]; t[0] += 1; t[1] += usize_tga
    with open('emi_til.csv', 'w', newline='') as c:
        w = csv.writer(c); w.writerow(['archive', 'nom', 'taille', 'coords', 'couches', 'sommets', 'images', 'bpp', 'larg', 'haut']); w.writerows(rows)
    print('--- .til : (archive, bpp) -> fichiers, tuiles 256x256, octets')
    for (a, bpp), (n, ni, s) in sorted(til.items()): print(f'{a:14s} {bpp:3d} bpp {n:4d} fichiers {ni:5d} tuiles {s/1048576:8.2f} Mo')
    print('--- .tga : (archive, type, bpp, largeur, hauteur) -> fichiers, octets (15 plus gros groupes)')
    for k, (n, s) in sorted(tga.items(), key=lambda x: -x[1][1])[:15]:
        print(f'{k[0]:14s} type {k[1]:2d} {k[2]:2d} bpp {k[3]:4d}x{k[4]:<4d} {n:4d} fichiers {s/1048576:7.2f} Mo')
    print('ecrit : emi_til.csv')

if __name__ == '__main__': main()
