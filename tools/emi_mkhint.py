#!/usr/bin/env python3
"""Aide du Monkey Kombat de la version PS2 (dc_menu.lua, fin : dc_mkh_*) : images et costumes du disque PS2.

  python3 tools/emi_mkhint.py <dossier du disque PS2 (ARTALL.M4B, ARTMON.M4B)> <dossier de sortie>

Ecrit dans le dossier de sortie les membres utiles (pentagramme, postures, fleches, touches) et mkhint.lst :
une ligne "fichier=nom/dans/monkey4-patch" par membre (arguments de tools/emi_dc_patch.py). Aucun .lua : un
script de plus changerait residualvm-prefs.lua (dofile ajoute) et rendrait les parties existantes illisibles.
Tout ou rien : code de sortie 1 si un membre manque.
- mk_pentagram.tga (256x256, 32 bits, 256 Ko) reduit a 128x128 (moyenne de 2x2) : 4 fois moins de RAM au
  decodage et de VRAM, a l'ecran il fait ~300 pixels de haut.
- Touches PS2 (fx/button_triangle|circle|x|square|question.tga, 16x16) redessinees : fleches de la croix dans
  l'ordre du jeu (mot 1 haut = triangle, 2 droite = rond, 3 bas = croix, 4 gauche = carre) et "?".
"""
import os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from emi_m4b import entries, read_member

# (archive, membre)
MEMBERS = [
    ('ARTALL', 'fx/ps2buttons.cosb'),
    ('ARTALL', 'fx/monkey_kombat/mk_arrow.cosb'),
    ('ARTALL', 'fx/monkey_kombat/mk_pentagram.cosb'),
    ('ARTALL', 'fx/monkey_kombat/mk_stances.cosb'),
    ('ARTALL', 'fx/button_circle.sprb'),
    ('ARTALL', 'fx/button_question.sprb'),
    ('ARTALL', 'fx/button_square.sprb'),
    ('ARTALL', 'fx/button_triangle.sprb'),
    ('ARTALL', 'fx/button_x.sprb'),
    ('ARTMON', 'fx/monkey_kombat/mk_arrow.sprb'),
    ('ARTMON', 'fx/monkey_kombat/mk_arrow.tga'),
    ('ARTMON', 'fx/monkey_kombat/mk_pentagram.sprb'),
    ('ARTMON', 'fx/monkey_kombat/mk_pentagram.tga'),
    ('ARTMON', 'fx/monkey_kombat/mk_stances.sprb'),
    ('ARTMON', 'fx/monkey_kombat/mk_stances.sur'),
    ('ARTMON', 'fx/monkey_kombat/mk_pent_hilite.tga'),
    ('ARTMON', 'fx/monkey_kombat/aa_stance.tga'),
    ('ARTMON', 'fx/monkey_kombat/bb_stance.tga'),
    ('ARTMON', 'fx/monkey_kombat/cc_stance.tga'),
    ('ARTMON', 'fx/monkey_kombat/dm_stance.tga'),
    ('ARTMON', 'fx/monkey_kombat/gg_stance.tga'),
]


def find_archive(d, name):
    for f in os.listdir(d):
        if f.lower() == name.lower() + '.m4b':
            return os.path.join(d, f)
    return None


def tga_read(b):
    """(largeur, hauteur, pixels BGRA ligne du haut d'abord) d'un TGA 32 bits non compresse."""
    idlen, cmap, typ = b[0], b[1], b[2]
    w, h, bpp, desc = struct.unpack_from('<HHBB', b, 12)
    if typ != 2 or cmap or bpp != 32:
        raise ValueError('TGA non gere (type %d, %d bits)' % (typ, bpp))
    p = 18 + idlen
    rows = [b[p + y * w * 4:p + (y + 1) * w * 4] for y in range(h)]
    if not desc & 0x20:
        rows.reverse()  # origine en bas : ligne du haut en dernier
    return w, h, rows


def tga_write(w, h, rows):
    """TGA 32 bits non compresse, origine en bas (comme ceux du jeu : descripteur 0x08)."""
    hdr = struct.pack('<BBBHHBHHHHBB', 0, 0, 2, 0, 0, 0, 0, 0, w, h, 32, 8)
    return hdr + b''.join(reversed(rows))


def half(b):
    w, h, rows = tga_read(b)
    out = []
    for y in range(0, h, 2):
        r0, r1 = rows[y], rows[y + 1]
        o = bytearray()
        for x in range(0, w, 2):
            i = x * 4
            for c in range(4):
                o.append((r0[i + c] + r0[i + 4 + c] + r1[i + c] + r1[i + 4 + c] + 2) // 4)
        out.append(bytes(o))
    return tga_write(w // 2, h // 2, out)


# Touches : 16x16, '#' blanc, 'o' contour noir
SHAPES = {
    'up': [
        '................',
        '.......oo.......',
        '......o##o......',
        '.....o####o.....',
        '....o######o....',
        '...o########o...',
        '..o##########o..',
        '..oooo####oooo..',
        '.....o####o.....',
        '.....o####o.....',
        '.....o####o.....',
        '.....o####o.....',
        '.....o####o.....',
        '.....oooooo.....',
        '................',
        '................',
    ],
    'question': [
        '................',
        '.....oooooo.....',
        '....o######o....',
        '...o###oo###o...',
        '...o##o..o##o...',
        '....oo..o###o...',
        '.......o###o....',
        '......o###o.....',
        '......o##o......',
        '......o##o......',
        '.......oo.......',
        '......oooo......',
        '......o##o......',
        '......o##o......',
        '.......oo.......',
        '................',
    ],
}


def rotate(shape, quarter):
    """Quart de tour dans le sens des aiguilles d'une montre, quarter fois."""
    s = shape
    for _ in range(quarter):
        s = [''.join(s[15 - y][x] for y in range(16)) for x in range(16)]
    return s


def button_tga(shape):
    rows = []
    for line in shape:
        r = bytearray()
        for ch in line:
            r += {'#': b'\xff\xff\xff\xff', 'o': b'\x00\x00\x00\xff'}.get(ch, b'\x00\x00\x00\x00')  # BGRA
        rows.append(bytes(r))
    return tga_write(16, 16, rows)


def main():
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    ps2, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    cache = {}
    lst = []
    for arc, mem in MEMBERS:
        if arc not in cache:
            path = find_archive(ps2, arc)
            if not path:
                print('  %s.M4B absent de %s' % (arc, ps2))
                return 1
            cache[arc] = (path, {n.lower(): (o, s) for n, o, s in entries(path)})
        path, idx = cache[arc]
        if mem.lower() not in idx:
            print('  %s absent de %s' % (mem, path))
            return 1
        o, s = idx[mem.lower()]
        with open(path, 'rb') as f:
            b = read_member(f, o, s)
        if mem.endswith('mk_pentagram.tga'):
            b = half(b)
        elif mem.endswith('_stance.tga') or mem.endswith('mk_pent_hilite.tga'):
            # 13/12 : postures (et surbrillance) a moitie de leur taille si 128 pixels ou plus : au combat contre
            # le roi singe (village, RAM au plus juste) deux postures manquaient a l'ecran
            try:
                w, h, _ = tga_read(b)
                if w >= 128 and h >= 128 and not (w & 1) and not (h & 1):
                    b = half(b)
                    print('  %s : %dx%d -> %dx%d' % (mem, w, h, w // 2, h // 2))
            except ValueError as e:
                print('  %s garde tel quel (%s)' % (mem, e))
        dst = os.path.join(out, mem.replace('/', '_'))
        open(dst, 'wb').write(b)
        lst.append('%s=%s' % (dst, mem))
    for name, shape in (('triangle', rotate(SHAPES['up'], 0)), ('circle', rotate(SHAPES['up'], 1)),
                        ('x', rotate(SHAPES['up'], 2)), ('square', rotate(SHAPES['up'], 3)),
                        ('question', SHAPES['question'])):
        mem = 'fx/button_%s.tga' % name
        dst = os.path.join(out, mem.replace('/', '_'))
        open(dst, 'wb').write(button_tga(shape))
        lst.append('%s=%s' % (dst, mem))
    # Pas de script .lua ajoute : emi_dc_patch.py ajouterait son dofile a residualvm-prefs.lua, et toute partie faite
    # avant deviendrait illisible ("le script residualvm-prefs.lua n'est pas celui de la partie", 13/12).
    open(os.path.join(out, 'mkhint.lst'), 'w').write('\n'.join(lst) + '\n')
    print('aide du Monkey Kombat (PS2) : %d fichiers' % len(lst))
    return 0


if __name__ == '__main__':
    sys.exit(main())
