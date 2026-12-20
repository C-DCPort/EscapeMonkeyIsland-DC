#!/usr/bin/env python3
"""Archive dcraw.m4b : les membres gzip des archives d'EMI, recopies decompresses, pour la Dreamcast.

Presque tous les membres des .m4b sont en gzip ; leur decompression par le SH4 (decors .til : ~400 ms par nouveau
plan ; animations, maillages, costumes, textures) coute cher. Le moteur (patch scummvm-emi-dcraw) ouvre dcraw.m4b
juste apres monkey4-patch.m4b : ses membres passent avant ceux des archives d'origine.

  python3 tools/emi_dcraw.py <dossier des donnees> <dcraw.m4b de sortie> [image .iso ou dossier du disque PS2]

Decors PS2 (3e argument) : les .til de la version PS2 sont en 16 bits (ARGB1555, deux fois plus petits que les
32 bits du PC). Ceux de tools/emi_ps2til.lst (nom, pc=CRC32 du decor PC decompresse, CRC32 admis du decor PS2)
ont les memes pixels que ceux du PC francais a l'arrondi 5 bits pres (meme format que la conversion faite par la
console) : ils sont repris de la PS2 si les deux CRC correspondent (donnees PC d'une autre langue : decor PC garde). Les autres decors PS2 different (couleurs retouchees, decoupage) : ceux du PC restent.
Liste faite avec le disque PS2 francais (SLES_502.26, 208 decors) ; le disque europeen anglais en a 150.

Ordre des archives = celui du moteur (engines/grim/resource.cpp) : le premier membre d'un nom l'emporte.
Tous les membres sont repris (bruts ou decompresses) : les archives listees dans dcraw.lst quittent le disque.
monkey4-patch.m4b n'est pas repris (il reste prioritaire, et la version du disque contient nos scripts).
"""
import collections, fnmatch, os, struct, sys, zlib
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from emi_m4b import entries
from emi_meshstrip import reorder as mesh_strips
from emi_meshdecim import decimate as mesh_decimate, load_list as decim_list, ratio_for as decim_ratio

# voix et musique (voice???, music?) non reprises : lues en flux, par gros blocs
ORDER = ['i9n.m4b', 'patch.m4b', 'art???.m4b', 'lip.m4b', 'local.m4b', 'sfx.m4b']
# gardees sur le disque meme si reprises : sans elles, le moteur cherche la mise a jour dans MonkeyUpdate.exe
KEEP = {'i9n.m4b', 'patch.m4b'}


def archives(data):
    names = sorted(f for f in os.listdir(data) if f.lower().endswith('.m4b') and os.path.isfile(os.path.join(data, f)))
    out = []
    for pat in ORDER:
        for f in names:
            if fnmatch.fnmatch(f.lower(), pat) and f not in out:
                out.append(f)
    return out


def til_layout(b):
    """(tuiles, bpp, description) d'un .til (format de BitmapData::loadTile) ; la description exclut le bpp."""
    bmo, nc, nl, nv = struct.unpack_from('<IIII', b, 4)
    p = 20 + 16 + nc * 16 + nl * 8 + nv * 12 + 16
    ni = struct.unpack_from('<I', b, p)[0]
    bpp = struct.unpack_from('<I', b, p + 20)[0]
    return ni, bpp, b[20:p], b[bmo + 128:bmo + 136]


def iso_m4b(iso):
    """[(nom, decalage)] des fichiers du repertoire racine d'une image ISO 9660 (disque PS2)."""
    out = []
    with open(iso, 'rb') as f:
        f.seek(16 * 2048)
        pvd = f.read(2048)
        if pvd[1:6] != b'CD001':
            raise ValueError('pas une image ISO 9660')
        lba, size = struct.unpack_from('<I', pvd, 158)[0], struct.unpack_from('<I', pvd, 166)[0]
        f.seek(lba * 2048)
        d = f.read(size)
    i = 0
    while i < len(d):
        n = d[i]
        if n == 0:
            i = (i // 2048 + 1) * 2048
            continue
        name = d[i + 33:i + 33 + d[i + 32]].decode('latin-1').split(';')[0]
        if not d[i + 25] & 2:
            out.append((name, struct.unpack_from('<I', d, i + 2)[0] * 2048))
        i += n
    return out


def labn(path, base):
    """[(nom, decalage absolu, taille)] d'une archive LABN placee a `base` dans `path`."""
    with open(path, 'rb') as f:
        f.seek(base)
        h = f.read(20)
        if h[:4] != b'LABN':
            raise ValueError('pas une archive LABN')
        count, strsize, stroff = struct.unpack_from('<III', h, 8)
        f.seek(base + stroff - 0x13d0f)
        st = bytes(c ^ 0x96 if c else 0 for c in f.read(strsize))
        f.seek(base + 20)
        t = f.read(16 * count)
    out = []
    for i in range(count):
        no, start, size, _r = struct.unpack_from('<IIII', t, 16 * i)
        out.append((st[no:st.index(0, no)].decode('latin-1').replace('\\', '/'), base + start, size))
    return out


def ps2_tiles(src):
    """{nom .til en minuscules: (fichier, decalage, taille, CRC admis)} pour les decors de tools/emi_ps2til.lst."""
    lst = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'emi_ps2til.lst')
    want = {}
    for l in open(lst):
        w = l.split()
        if w:
            want[w[0].lower()] = (int(w[1][3:], 16), {int(c, 16) for c in w[2:]})
    if os.path.isdir(src):
        arcs = [(os.path.join(src, a), a, 0) for a in sorted(os.listdir(src))]
    else:
        arcs = [(src, a, off) for a, off in iso_m4b(src)]
    out = {}
    for path, a, base in arcs:
        if not a.lower().endswith('.m4b') or not (a.lower().startswith('art') or a.lower() == 'local.m4b'):
            continue
        try:
            for name, off, size in labn(path, base):
                k = name.lower()
                if k in want and k not in out:
                    out[k] = (path, off, size, want[k])
        except (ValueError, OSError) as e:
            print(f'PS2 {a} : ignore ({e})')
    return out


def is_gz(path, off):
    with open(path, 'rb') as f:
        f.seek(off)
        return f.read(3) == b'\x1f\x8b\x08'


def read_u(path, off, size):
    with open(path, 'rb') as f:
        f.seek(off)
        b = f.read(size)
    return zlib.decompress(b, 16 + zlib.MAX_WBITS) if b[:3] == b'\x1f\x8b\x08' else b


def main():
    if len(sys.argv) not in (3, 4):
        raise SystemExit(__doc__)
    data, dst = sys.argv[1], sys.argv[2]
    ps2 = ps2_tiles(sys.argv[3]) if len(sys.argv) == 4 and sys.argv[3] else {}
    nps2 = [0, 0, 0]  # decors repris de la PS2, octets PC evites, refus
    # 1. inventaire : membres gzip, dans l'ordre de priorite du moteur
    seen = set()
    members = []  # (nom, archive, decalage, taille sur disque, taille brute, gzip ?)
    covered = []  # archives entierement reprises (build.sh les retire du disque)
    for a in archives(data):
        path = os.path.join(data, a)
        try:
            ents = entries(path)
        except (ValueError, OSError) as e:
            print(f'{a} : ignore ({e})')
            continue
        with open(path, 'rb') as f:
            for name, off, size in ents:
                key = name.lower().replace('\\', '/')
                if key in seen:
                    continue
                seen.add(key)  # un membre brut masque aussi les suivants du meme nom
                if key in ps2:
                    # decor PS2 16 bits, verifie contre celui du PC : meme decoupage, meme nombre de tuiles
                    pp, po, ps, crcs = ps2[key]
                    try:
                        u2, u1 = read_u(pp, po, ps), read_u(path, off, size)
                        l2, l1 = til_layout(u2), til_layout(u1)
                        ok = zlib.crc32(u1) == crcs[0] and zlib.crc32(u2) in crcs[1] and l2[1] == 16 and l1[1] == 32 and l2[0] == l1[0] and l2[2] == l1[2] and l2[3] == l1[3]
                    except (zlib.error, struct.error, IndexError, OSError):
                        ok = False
                    if ok:
                        members.append((name, pp, po, ps, len(u2), is_gz(pp, po)))
                        nps2[0] += 1
                        nps2[1] += len(u1) - len(u2)
                        continue
                    nps2[2] += 1
                    print(f'decor {name} (PS2 ou PC) different de celui verifie : celui du PC reste')
                f.seek(off)
                if size < 18 or f.read(3) != b'\x1f\x8b\x08':
                    # membre deja brut : recopie tel quel, pour que l'archive d'origine puisse quitter le disque
                    members.append((name, path, off, size, size, False))
                    continue
                f.seek(off + size - 4)
                usize = struct.unpack('<I', f.read(4))[0]
                members.append((name, path, off, size, usize, True))
        if a.lower() not in KEEP:
            covered.append(a)
    # 1 bis. maillages alleges (tools/emi_meshdecim.lst : motif ratio) : moins de sommets en RAM (village de l'ile aux
    # singes : chaque singe garde sa copie des sommets). Faits avant la table : leur taille change.
    decim = decim_list(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'emi_meshdecim.lst'))
    ndec = [0, 0, 0, 0, 0]  # maillages, triangles avant / apres, octets avant / apres
    light = {}
    for i, (name, path, off, size, usize, gz) in enumerate(members):
        if not name.lower().endswith('.meshb') or decim_ratio(name, decim) is None:
            continue
        u = read_u(path, off, size)
        u2, ta, tb, va, vb = mesh_decimate(u, decim_ratio(name, decim))
        if len(u2) < len(u):
            light[name] = u2
            members[i] = (name, path, off, size, len(u2), gz)
            ndec[0] += 1; ndec[1] += ta; ndec[2] += tb; ndec[3] += len(u); ndec[4] += len(u2)
            print(f'  allege {name} : triangles {ta} -> {tb}, sommets {va} -> {vb}')
    # 2. archive LABN (format de engines/grim/lab.cpp, comme tools/emi_dc_patch.py), ecrite au fil de l'eau
    names = b''
    offs = []
    for m in members:
        offs.append(len(names))
        names += m[0].replace('/', '\\').encode('latin-1') + b'\0'
    enc = bytes(c ^ 0x96 if c else 0 for c in names)
    table_off = 20 + 16 * len(members)
    pos = table_off + len(enc)
    recs = b''
    for m, no in zip(members, offs):
        recs += struct.pack('<IIII', no, pos, m[4], 0)
        pos += m[4]
    tmp = dst + '.tmp'
    per = collections.defaultdict(lambda: [0, 0, 0])
    nstrip = [0, 0]  # maillages / faces reordonnes en bandes
    with open(tmp, 'wb') as o:
        o.write(b'LABN' + struct.pack('<IIII', 0x10000, len(members), len(enc), table_off + 0x13d0f))
        o.write(recs)
        o.write(enc)
        cur = None
        for name, path, off, size, usize, gz in members:
            if cur is None or cur.name != path:
                if cur:
                    cur.close()
                cur = open(path, 'rb')
            cur.seek(off)
            if name in light:
                u = light[name]  # maillage allege (passe 1 bis)
            else:
                u = zlib.decompress(cur.read(size), 16 + zlib.MAX_WBITS) if gz else cur.read(size)
            if len(u) != usize:
                raise SystemExit(f'{name} : taille decompressee {len(u)} au lieu de {usize}')
            if name.lower().endswith('.meshb'):
                # triangles remis en ordre de bandes (tools/emi_meshstrip.py) : meme taille, memes triangles
                u, nf = mesh_strips(u)
                nstrip[0] += 1 if nf else 0
                nstrip[1] += nf
            o.write(u)
            p = per[os.path.splitext(name.lower())[1]]
            p[0] += 1
            p[1] += usize
            p[2] += size
        if cur:
            cur.close()
    os.replace(tmp, dst)
    print(f'maillages en bandes de triangles : {nstrip[1]} faces reordonnees dans {nstrip[0]} maillages')
    print(f'maillages alleges (emi_meshdecim.lst) : {ndec[0]}, triangles {ndec[1]} -> {ndec[2]}, '
          f'{ndec[3] // 1024} -> {ndec[4] // 1024} Ko')
    if ps2:
        print(f'decors PS2 16 bits : {nps2[0]} repris ({nps2[1] / 1048576:.0f} Mo de moins a lire), {nps2[2]} refuse(s)')
    # archives remplacees : liste a cote de dcraw.m4b (build.sh les exclut du disque, leurs membres sont tous ici)
    with open(os.path.splitext(dst)[0] + '.lst', 'w') as l:
        for a in covered:
            l.write(a + '\n')
    src = sum(os.path.getsize(os.path.join(data, a)) for a in covered)
    print(f'archives remplacees ({src / 1048576:.0f} Mo, retirees du disque) : {" ".join(covered)}')
    for ext, p in sorted(per.items(), key=lambda kv: -kv[1][1])[:10]:
        print(f'  {ext or "(sans)":8s} {p[0]:6d} fichiers {p[1] / 1048576:7.1f} Mo (gzip {p[2] / 1048576:6.1f} Mo)')
    tot = [sum(p[i] for p in per.values()) for i in range(3)]
    print(f'{dst} : {tot[0]} fichiers, {tot[1] / 1048576:.0f} Mo (au lieu de {tot[2] / 1048576:.0f} Mo dans les archives), '
          f'index ~{(16 * len(members) + len(names)) // 1024} Ko de RAM sur la console')


if __name__ == '__main__':
    main()
