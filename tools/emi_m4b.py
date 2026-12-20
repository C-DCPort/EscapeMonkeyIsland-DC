#!/usr/bin/env python3
"""Contenu des archives .m4b d'Escape from Monkey Island (format LABN « Monkey4 », comme engines/grim/lab.cpp).

  emi_m4b.py list  fichier.m4b [autre.m4b ...]   -> tableau + emi_m4b.csv (archive, nom, decalage, taille)
  emi_m4b.py ext   fichier.m4b [...]             -> resume par extension (nombre, Mo)
  emi_m4b.py hex   fichier.m4b nom [n]           -> n premiers octets (256 par defaut) d'un membre, en hexa
  emi_m4b.py get   fichier.m4b nom sortie        -> extrait un membre (decompresse) dans un fichier

Pour tout un dossier :   python3 emi_m4b.py ext $(find data -iname '*.m4b')
"""
import csv, os, struct, sys, collections

def entries(path):
    with open(path, 'rb') as f:
        h = f.read(20)
        if h[:4] != b'LABN': raise ValueError('pas une archive LABN')
        count, strsize, stroff = struct.unpack_from('<III', h, 8)
        stroff -= 0x13d0f
        f.seek(stroff); st = bytearray(f.read(strsize))
        for i, c in enumerate(st):
            if c: st[i] = c ^ 0x96
        f.seek(20); out = []
        for _ in range(count):
            no, start, size, _r = struct.unpack('<IIII', f.read(16))
            name = bytes(st[no:st.index(0, no)]).decode('latin-1').replace('\\', '/')
            out.append((name, start, size))
    return out

def read_member(f, off, size):
    """Octets d'un membre ; décompressés s'ils sont en gzip (cas de presque tous les membres d'EMI)."""
    import zlib
    f.seek(off); b = f.read(size)
    if b[:3] == b'\x1f\x8b\x08':
        try: return zlib.decompress(b, 16 + zlib.MAX_WBITS)
        except zlib.error: return b
    return b

def usize(f, off, size):
    """Taille décompressée sans décompresser : les 4 derniers octets d'un gzip (ISIZE)."""
    f.seek(off); h = f.read(3)
    if h == b'\x1f\x8b\x08' and size >= 18:
        f.seek(off + size - 4); return struct.unpack('<I', f.read(4))[0]
    return size

def main():
    if len(sys.argv) < 3 or sys.argv[1] not in ('list', 'ext', 'hex', 'get'): raise SystemExit(__doc__)
    cmd = sys.argv[1]
    if cmd in ('hex', 'get'):
        path, name = sys.argv[2], sys.argv[3].lower().replace('\\', '/')
        for n, off, size in entries(path):
            if n.lower() == name:
                with open(path, 'rb') as f:
                    b = read_member(f, off, size); size = len(b)
                if cmd == 'get': open(sys.argv[4], 'wb').write(b); print(f'{n} : {size} octets -> {sys.argv[4]}')
                else:
                    k = int(sys.argv[4]) if len(sys.argv) > 4 else 256
                    print(f'{n} : {size} octets (decompresse), decalage {off}')
                    for i in range(0, min(k, size), 16):
                        c = b[i:i + 16]; print(f'{i:06x}  {c.hex(" "):47s}  {"".join(chr(x) if 32 <= x < 127 else "." for x in c)}')
                return
        raise SystemExit(f'{name} : introuvable dans {path}')
    rows = []; ext = collections.defaultdict(lambda: [0, 0, 0])
    for p in sys.argv[2:]:
        try: es = entries(p)
        except Exception as e: print(f'{p} : {e}'); continue
        base = os.path.basename(p)
        with open(p, 'rb') as f:
            for name, start, size in es:
                u = usize(f, start, size)
                rows.append((base, name, start, size, u))
                e = ext[(base, os.path.splitext(name)[1].lower())]; e[0] += 1; e[1] += size; e[2] += u
    if cmd == 'list':
        for r in rows: print(f'{r[0]:16s} {r[3]:>11,d} -> {r[4]:>11,d}  {r[1]}')
        with open('emi_m4b.csv', 'w', newline='') as c:
            w = csv.writer(c); w.writerow(['archive', 'nom', 'decalage', 'taille', 'taille_decompressee']); w.writerows(rows)
        print('ecrit : emi_m4b.csv')
    else:
        for (b, x), (n, s, u) in sorted(ext.items()): print(f'{b:16s} {x or "(sans)":8s} {n:6d} fichiers {s/1048576:9.2f} Mo (decompresse {u/1048576:9.2f} Mo)')

if __name__ == '__main__': main()
