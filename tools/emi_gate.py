#!/usr/bin/env python3
"""Fond de l'ecran d'avertissement du VMU (dcVmuGate, dc/emi/dc_gate_draw.h) fait avec les images du jeu PS2.

  emi_gate.py <ARTALL.M4B PS2> <LOCAL.M4B PS2> <sortie dcgate.bin> [apercu.png]

Plage de sable (fx/sand/sand.tga, ecran des sauvegardes PS2), logo (fx/mk4logo.tga de LOCAL.M4B), tete de mort et
coffre au tresor enfouis (fx/sand/sand_skull.tga, sand_treasurechest1.tga), carte au tresor dechiree pour le texte
(fx/paper.tga de LOCAL.M4B), vagues qui viennent mourir en bas. Python seul (pas de PIL sur la machine du build).

dcgate.bin : 'EMIGATE1', puis 6 uint16 (largeur 640, hauteur 480, panneau x, y, largeur, hauteur), 4 octets nuls,
puis 640x480 pixels RGB565 (petit-boutiste), ligne par ligne. La console y ecrit seulement le texte.
"""
import math, os, struct, sys, zlib
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from emi_m4b import entries

W, H = 640, 480
PANEL = (34, 150, 572, 232)      # x, y, largeur, hauteur du papier (texte dedans)
SEA = 440                        # ligne moyenne du bord de l'eau


def member(path, name):
    with open(path, 'rb') as f:
        for n, off, size in entries(path):
            if n.lower() == name:
                f.seek(off); b = f.read(size)
                return zlib.decompress(b, 16 + zlib.MAX_WBITS) if b[:3] == b'\x1f\x8b\x08' else b
    raise SystemExit(f'{name} absent de {path}')


def tga(b):
    """[(r, g, b, a)] ligne par ligne depuis le haut, largeur, hauteur (TGA non compresse 24/32 bits)"""
    idl, cmt, typ = b[0], b[1], b[2]
    w, h = struct.unpack_from('<HH', b, 12); bpp, desc = b[16], b[17]
    if typ != 2 or bpp not in (24, 32) or cmt: raise SystemExit('TGA non gere')
    by = bpp // 8; p = 18 + idl
    rows = []
    for y in range(h):
        r = []
        for x in range(w):
            o = p + (y * w + x) * by
            r.append((b[o + 2], b[o + 1], b[o], b[o + 3] if by == 4 else 255))
        rows.append(r)
    if not desc & 0x20: rows.reverse()   # origine en bas
    return rows, w, h


def sample(img, w, h, u, v):
    """bilineaire, u v en pixels de l'image source (bords repetes)"""
    u = min(max(u - 0.5, 0), w - 1.001); v = min(max(v - 0.5, 0), h - 1.001)
    x, y = int(u), int(v); fx, fy = u - x, v - y
    a, b, c, d = img[y][x], img[y][x + 1], img[y + 1][x], img[y + 1][x + 1]
    return tuple(a[k] * (1 - fx) * (1 - fy) + b[k] * fx * (1 - fy) + c[k] * (1 - fx) * fy + d[k] * fx * fy for k in range(4))


def blit(fb, src, x0, y0, dw, dh, box=None, alpha=1.0):
    img, w, h = src
    bx0, by0, bx1, by1 = box or (0, 0, w, h)
    for y in range(max(0, y0), min(H, y0 + dh)):
        for x in range(max(0, x0), min(W, x0 + dw)):
            r, g, b, a = sample(img, w, h, bx0 + (x - x0 + 0.5) * (bx1 - bx0) / dw, by0 + (y - y0 + 0.5) * (by1 - by0) / dh)
            a = a / 255 * alpha
            if a <= 0: continue
            o = fb[y][x]
            fb[y][x] = (o[0] + (r - o[0]) * a, o[1] + (g - o[1]) * a, o[2] + (b - o[2]) * a)


def main():
    if len(sys.argv) < 4: raise SystemExit(__doc__)
    art, loc, out = sys.argv[1:4]
    sand = tga(member(art, 'fx/sand/sand.tga'))
    skull = tga(member(art, 'fx/sand/sand_skull.tga'))
    chest = tga(member(art, 'fx/sand/sand_treasurechest1.tga'))
    logo = tga(member(loc, 'fx/mk4logo.tga'))
    paper = tga(member(loc, 'fx/paper.tga'))
    # sable en mosaique (256x256 qui se raccorde), un peu assombri vers les bords
    s, sw, sh = sand
    fb = []
    for y in range(H):
        row = []
        for x in range(W):
            r, g, b, _ = s[y % sh][x % sw]
            dx, dy = (x - W / 2) / (W / 2), (y - H / 2) / (H / 2)
            k = 1.0 - 0.10 * (dx * dx + dy * dy)
            row.append((r * k * 1.02, g * k * 0.96, b * k * 0.84))   # sable plus chaud
        fb.append(row)
    # objets enfouis de part et d'autre du logo, logo au milieu
    blit(fb, skull, 22, 6, 128, 136, (36, 62, 196, 232))
    blit(fb, chest, 476, 8, 148, 138, (12, 18, 248, 238))
    blit(fb, logo, 320 - 144, 2, 288, 144)
    # carte au tresor : ombre douce, papier etire, interieur eclairci pour le texte
    px, py, pw, ph = PANEL
    pimg, pwi, phi = paper
    for y in range(py, py + ph):
        for x in range(px, px + pw):
            a = sample(pimg, pwi, phi, (x - px - 5 + 0.5) * pwi / pw, (y - py - 6 + 0.5) * phi / ph)[3] / 255 * 0.45
            o = fb[y][x]
            fb[y][x] = (o[0] * (1 - a), o[1] * (1 - a), o[2] * (1 - a))
    for y in range(py, py + ph):
        for x in range(px, px + pw):
            r, g, b, a = sample(pimg, pwi, phi, (x - px + 0.5) * pwi / pw, (y - py + 0.5) * phi / ph)
            a /= 255
            if a <= 0: continue
            # eclaircissement : plein au centre, nul pres des bords dechires (dessins de la carte encore visibles)
            ex = min(x - px, px + pw - 1 - x) / 70; ey = min(y - py, py + ph - 1 - y) / 40
            l = 0.62 * min(1.0, ex, ey)
            r, g, b = r + (246 - r) * l, g + (232 - g) * l, b + (200 - b) * l
            o = fb[y][x]
            fb[y][x] = (o[0] + (r - o[0]) * a, o[1] + (g - o[1]) * a, o[2] + (b - o[2]) * a)
    # bord de mer : sable mouille, eau transparente puis plus profonde, deux lignes d'ecume
    seed = 12345
    for x in range(W):
        edge = SEA + 5 * math.sin(x / 53.0) + 2.5 * math.sin(x / 17.0 + 1.3) + 1.2 * math.sin(x / 6.1 + 0.4)
        foam2 = edge + 16 + 3 * math.sin(x / 29.0 + 2.0) + 1.5 * math.sin(x / 8.0)
        for y in range(int(edge) - 22, H):
            seed = (seed * 1103515245 + 12345) & 0x7fffffff
            n = ((seed >> 16) & 7) - 3.5
            o = fb[y][x]
            d = y - edge
            if d < 0:   # sable mouille, plus sombre et plus brun pres de l'eau
                k = ((d + 22) / 22) ** 2 * 0.30
                c = (o[0] * (1 - k), o[1] * (1 - k), o[2] * (1 - k * 0.8))
            else:
                t = min(1.0, d / 40)
                wr, wg, wb = 92 + (22 - 92) * t, 182 + (96 - 182) * t, 186 + (150 - 186) * t
                a = 0.45 + 0.5 * t
                c = (o[0] + (wr - o[0]) * a + n, o[1] + (wg - o[1]) * a + n, o[2] + (wb - o[2]) * a + n)
            for fy, wdt, st in ((edge + 1.2, 2.2, 0.95), (foam2, 1.6, 0.45)):
                f = max(0.0, 1 - abs(y - fy) / wdt) * st
                if f > 0:
                    c = (c[0] + (252 - c[0]) * f, c[1] + (252 - c[1]) * f, c[2] + (246 - c[2]) * f)
            fb[y][x] = c
    pix = bytearray()
    for row in fb:
        for r, g, b in row:
            r = min(255, max(0, int(r + 0.5))); g = min(255, max(0, int(g + 0.5))); b = min(255, max(0, int(b + 0.5)))
            pix += struct.pack('<H', ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3))
    with open(out, 'wb') as f:
        f.write(b'EMIGATE1' + struct.pack('<6H', W, H, *PANEL) + bytes(4) + pix)
    print(f'ecran du VMU : {out} ({len(pix) + 24} octets)')
    if len(sys.argv) > 4:
        from PIL import Image
        Image.frombytes('RGB', (W, H), bytes(min(255, max(0, int(c + 0.5))) for row in fb for p in row for c in p)).save(sys.argv[4])


if __name__ == '__main__':
    main()
