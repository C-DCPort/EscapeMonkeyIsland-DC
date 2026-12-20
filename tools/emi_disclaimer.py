#!/usr/bin/env python3
"""Images de l'avertissement du debut (dcDisclaimer, dc/emi/dc_vmu.cpp, dessin dans dc/emi/dc_disc_draw.h).

  emi_disclaimer.py <artMel.m4b PC> <artAll.m4b PC> <sortie dcdisc.bin> [apercu.png]

Fond : le singe a la longue-vue du generique (cdt_cred1.til), remonte de 50 points, avec un panneau sombre
borde d'or pour le texte et deux torches plantees a ses coins. L'oeil du singe est vide (iris efface, blanc de
l'oeil reconstitue) : la console y dessine l'iris qui bouge et la paupiere qui cligne. Morceaux animes du jeu :
flammes de torche (fx/torch/torch02a001-016), etincelles de meche (fx/fuse/fuse01-08), scintillements
(fx/twinkle/twinkle01-05). Python seul (pas de PIL sur la machine du build, sauf pour l'apercu).

dcdisc.bin, petit-boutiste :
  'EMIDISC1', 16 uint16 : largeur 640, hauteur 480, panneau x y l h, oeil x y l h, centre de l'iris x y,
                          paupiere RGB565, bord de paupiere RGB565, nombre de morceaux, rayon du morceau iris
  fond 640x480 RGB565 ; masque du blanc de l'oeil (l*h octets 0..255, complete a un nombre pair)
  morceaux : uint16 l, h ; l*h RGB565 ; l*h octets d'opacite (completes a un nombre pair)
  ordre : 16 flammes 52x104, 8 etincelles 32x32, 5 scintillements 32x32, 1 iris
"""
import math, os, struct, sys, zlib
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from emi_m4b import entries

W, H = 640, 480
SHIFT = 50                        # image du generique remontee (l'oeil au-dessus du panneau)
PANEL = (20, 258, 600, 214)       # x, y, largeur, hauteur
EYE_C = (506, 237 - SHIFT)        # centre de l'iris dans le fond
IRIS_R = 23.5
EYE = (470, 200 - SHIFT, 80, 76)  # rectangle de l'oeil (blanc + bord)
TORCH = (52, 104)
TORCH_X = (34, 606)               # manches des torches, aux coins du panneau


def member(path, name):
    with open(path, 'rb') as f:
        for n, off, size in entries(path):
            if n.lower() == name:
                f.seek(off); b = f.read(size)
                return zlib.decompress(b, 16 + zlib.MAX_WBITS) if b[:3] == b'\x1f\x8b\x08' else b
    raise SystemExit(f'{name} absent de {path}')


def tga(b):
    """[[(r, g, b, a)]] depuis le haut, largeur, hauteur (TGA non compresse 24/32 bits)"""
    idl, cmt, typ = b[0], b[1], b[2]
    w, h = struct.unpack_from('<HH', b, 12); bpp, desc = b[16], b[17]
    if typ != 2 or bpp not in (24, 32) or cmt: raise SystemExit('TGA non gere')
    by = bpp // 8; p = 18 + idl
    rows = [[(b[p + (y * w + x) * by + 2], b[p + (y * w + x) * by + 1], b[p + (y * w + x) * by],
              b[p + (y * w + x) * by + 3] if by == 4 else 255) for x in range(w)] for y in range(h)]
    if not desc & 0x20: rows.reverse()
    return rows, w, h


def til_render(b):
    """image plein ecran d'un .til du generique (quads par 4 en coordonnees -1..1), [[(r, g, b)]]"""
    import emi_tilvq
    emi_tilvq.TILE = 256
    _id, bmo, nc, nl, nv = struct.unpack_from('<5I', b, 0)
    p = 36
    tex = struct.unpack_from('<%df' % (nc * 4), b, p); p += nc * 16
    layers = [struct.unpack_from('<2I', b, p + 8 * i) for i in range(nl)]; p += 8 * nl
    verts = [struct.unpack_from('<3I', b, p + 12 * i) for i in range(nv)]
    tiles = emi_tilvq.til_tiles(b)
    img = [[(0, 0, 0)] * W for _ in range(H)]
    off, num = layers[0]
    for i in range(off, off + num):
        tid, pos, cnt = verts[i]
        rgba, _fmt, tw, th = tiles[tid]
        for qk in range(0, cnt, 4):
            q = [tex[(pos + qk + k) * 4:(pos + qk + k) * 4 + 4] for k in range(4)]
            xs = [c[0] for c in q]; ys = [c[1] for c in q]
            x0 = round((min(xs) + 1) / 2 * W); x1 = round((max(xs) + 1) / 2 * W)
            y0 = round((1 - max(ys)) / 2 * H); y1 = round((1 - min(ys)) / 2 * H)
            u0 = min(c[2] for c in q); u1 = max(c[2] for c in q)
            v0 = min(c[3] for c in q); v1 = max(c[3] for c in q)
            tl = min(q, key=lambda c: (c[0], -c[1]))
            ul, vt = tl[2], tl[3]
            ur = u1 if ul == u0 else u0; vb = v1 if vt == v0 else v0
            for y in range(max(0, y0), min(H, y1)):
                ty = min(th - 1, int((vt + (vb - vt) * (y + 0.5 - y0) / (y1 - y0)) * th))
                row = img[y]
                for x in range(max(0, x0), min(W, x1)):
                    tx = min(tw - 1, int((ul + (ur - ul) * (x + 0.5 - x0) / (x1 - x0)) * tw))
                    o = (ty * 256 + tx) * 4
                    row[x] = (rgba[o], rgba[o + 1], rgba[o + 2])
    return img


def shrink(src, dw, dh):
    """reduction par moyenne (alpha premultiplie) -> [[(r, g, b, a)]]"""
    img, w, h = src
    out = []
    for y in range(dh):
        sy0, sy1 = y * h / dh, (y + 1) * h / dh
        row = []
        for x in range(dw):
            sx0, sx1 = x * w / dw, (x + 1) * w / dw
            acc = [0.0] * 4; n = 0.0
            for yy in range(int(sy0), max(int(sy0) + 1, math.ceil(sy1))):
                for xx in range(int(sx0), max(int(sx0) + 1, math.ceil(sx1))):
                    r, g, b, a = img[min(yy, h - 1)][min(xx, w - 1)]
                    acc[0] += r * a; acc[1] += g * a; acc[2] += b * a; acc[3] += a; n += 1
            a = acc[3] / n
            row.append((acc[0] / acc[3], acc[1] / acc[3], acc[2] / acc[3], a) if acc[3] else (0, 0, 0, 0))
        out.append(row)
    return out


def rgb565(r, g, b):
    r = min(255, max(0, int(r + 0.5))); g = min(255, max(0, int(g + 0.5))); b = min(255, max(0, int(b + 0.5)))
    return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)


def sprite(rows, amul=1.0):
    h, w = len(rows), len(rows[0])
    pix = b''.join(struct.pack('<H', rgb565(*p[:3])) for row in rows for p in row)
    alpha = bytes(min(255, int(p[3] * amul + 0.5)) for row in rows for p in row)
    if len(alpha) & 1: alpha += b'\0'
    return struct.pack('<2H', w, h) + pix + alpha


def lum(c):
    return 0.3 * c[0] + 0.59 * c[1] + 0.11 * c[2]


def main():
    if len(sys.argv) < 4: raise SystemExit(__doc__)
    mel, art, out = sys.argv[1:4]
    src = til_render(member(mel, 'cdt_cred1.til'))
    # image remontee, bas complete par la derniere ligne (sous le panneau)
    fb = [list(src[min(H - 1, y + SHIFT)]) for y in range(H)]
    fb = [[(float(r), float(g), float(b)) for r, g, b in row] for row in fb]

    # --- oeil : iris decoupe (morceau), blanc reconstitue dessous, masque du blanc
    cx, cy = EYE_C
    ex, ey, ew, eh = EYE
    ir = int(math.ceil(IRIS_R)) + 1
    iris = []
    for y in range(cy - ir, cy + ir):
        row = []
        for x in range(cx - ir, cx + ir):
            d = math.hypot(x + 0.5 - cx, y + 0.5 - cy)
            a = max(0.0, min(1.0, IRIS_R + 0.5 - d)) * 255
            row.append(fb[y][x] + (a,))
        iris.append(row)
    # ouverture de l'oeil : tout ce qui est a l'interieur du trait sombre qui l'entoure (remplissage depuis l'iris)
    keep = [[0] * ew for _ in range(eh)]
    disk = lambda j, i: math.hypot(ex + i + 0.5 - cx, ey + j + 0.5 - cy) < IRIS_R + 0.5
    st = [(j, i) for j in range(eh) for i in range(ew) if disk(j, i)]
    while st:
        j, i = st.pop()
        if 0 <= j < eh and 0 <= i < ew and not keep[j][i] and (disk(j, i) or lum(fb[ey + j][ex + i]) >= 45):
            keep[j][i] = 1; st += [(j + 1, i), (j - 1, i), (j, i + 1), (j, i - 1)]
    for j in range(eh):                        # trous bouches ligne par ligne (reflets sombres de l'iris)
        xs = [i for i in range(ew) if keep[j][i]]
        if xs:
            for i in range(xs[0], xs[-1] + 1): keep[j][i] = 1
    if sum(map(sum, keep)) > ew * eh * 0.7: raise SystemExit("oeil du singe introuvable (cdt_cred1.til different ?)")
    # blanc sous l'iris : projection depuis le blanc qui l'entoure, a la meme direction, melee a la couleur
    # moyenne du blanc vers le centre (ombre du haut de l'oeil gardee, pas de bandes)
    white = [fb[ey + j][ex + i] for j in range(eh) for i in range(ew)
             if keep[j][i] and math.hypot(ex + i + 0.5 - cx, ey + j + 0.5 - cy) > IRIS_R + 2.5 and lum(fb[ey + j][ex + i]) > 110]
    mean = tuple(sum(c[k] for c in white) / len(white) for k in range(3))
    orig = [row[:] for row in fb]
    for y in range(cy - ir, cy + ir):
        for x in range(cx - ir, cx + ir):
            r = math.hypot(x + 0.5 - cx, y + 0.5 - cy)
            if r >= IRIS_R + 2.5: continue
            th = math.atan2(y + 0.5 - cy, x + 0.5 - cx)
            rc = None
            for rr in (IRIS_R + 4, IRIS_R + 6, IRIS_R + 9):
                qx, qy = int(cx + rr * math.cos(th)), int(cy + rr * math.sin(th))
                c = orig[qy][qx]
                if 0 <= qy - ey < eh and 0 <= qx - ex < ew and keep[qy - ey][qx - ex] and lum(c) > 90:
                    rc = c; break
            rc = rc or mean
            f = min(1.0, r / IRIS_R) ** 2
            fb[y][x] = tuple(rc[k] * f + mean[k] * (1 - f) for k in range(3))
    # bord adouci du masque (1 point)
    m8 = bytearray()
    for j in range(eh):
        for i in range(ew):
            if keep[j][i]:
                n = sum(keep[jj][ii] for jj in (j - 1, j, j + 1) for ii in (i - 1, i, i + 1)
                        if 0 <= jj < eh and 0 <= ii < ew)
                m8.append(255 if n == 9 else 150)
            else:
                m8.append(0)
    if len(m8) & 1: m8.append(0)
    lid = fb[ey - 20][cx]                     # fourrure au-dessus de l'oeil
    lid = tuple(c * 1.15 for c in lid)
    edge = (40, 20, 8)

    # --- panneau : bois sombre translucide, coins arrondis, double filet d'or
    px, py, pw, ph = PANEL
    R = 12
    for y in range(py - 6, py + ph + 6):
        for x in range(px - 6, px + pw + 6):
            if not (0 <= x < W and 0 <= y < H): continue
            dx = max(px + R - x, 0, x - (px + pw - 1 - R)); dy = max(py + R - y, 0, y - (py + ph - 1 - R))
            d = math.hypot(dx, dy) - R          # < 0 dedans
            o = fb[y][x]
            if d > 0:                            # ombre portee douce autour
                k = max(0.0, 1 - d / 6) * 0.5
                fb[y][x] = tuple(c * (1 - k) for c in o)
                continue
            k = 0.80
            t = (y - py) / ph
            base = (26 - 10 * t, 16 - 6 * t, 10 - 4 * t)
            c = tuple(o[i] * (1 - k) + base[i] * k for i in range(3))
            dd = -d
            if dd < 2.5: c = (214, 170, 72) if dd > 0.6 else (120, 90, 36)
            elif dd < 4.5: c = (36, 22, 10)
            elif dd < 6: c = (150, 116, 50)
            fb[y][x] = c
    # filet sous le titre : ligne d'or qui s'efface vers les bords, losange au milieu
    ry = py + 48
    for x in range(px + 60, px + pw - 60):
        f = 1 - abs(x - (px + pw / 2)) / (pw / 2 - 60)
        fb[ry][x] = tuple(fb[ry][x][i] + ((200, 160, 64)[i] - fb[ry][x][i]) * min(1, f * 1.6) for i in range(3))
    mx = px + pw // 2
    for k in range(6):
        for x in range(mx - k, mx + k + 1):
            fb[ry - 5 + k][x] = fb[ry + 5 - k][x] = (224, 184, 80)
    # manches des torches (bois, cerclage de fer), au-dessus des coins du panneau
    for tx in TORCH_X:
        for y in range(py - 46, py + 8):
            for x in range(tx - 5, tx + 6):
                f = (x - tx) / 5.5
                sh = 1 - 0.55 * f * f + (0.25 if f < -0.2 else 0)
                c = (110 * sh, 64 * sh, 30 * sh)
                if py - 46 <= y < py - 40 or py - 22 <= y < py - 18:
                    c = (70 * sh + 30, 70 * sh + 30, 74 * sh + 34)
                fb[y][x] = c
        for y in range(py - 52, py - 44):      # coupelle noircie ou repose la flamme
            w = 8 - (py - 44 - y) // 3
            for x in range(tx - w, tx + w + 1):
                fb[y][x] = (40, 30, 26)

    pix = b''.join(struct.pack('<H', rgb565(*p)) for row in fb for p in row)
    spr = []
    for i in range(1, 17):
        spr.append(sprite(shrink(tga(member(art, 'fx/torch/torch02a%03d.tga' % i)), *TORCH)))
    for i in range(1, 9):
        img, w, h = tga(member(art, 'fx/fuse/fuse%02d.tga' % i))
        spr.append(sprite(img))
    for i in range(1, 6):
        img, w, h = tga(member(art, 'fx/twinkle/twinkle%02d.tga' % i))
        spr.append(sprite(img, 2.6))          # tres pale dans le jeu (opacite 96 au plus)
    spr.append(sprite(iris))
    hdr = b'EMIDISC1' + struct.pack('<16H', W, H, *PANEL, *EYE, cx, cy, rgb565(*lid), rgb565(*edge), len(spr), ir)
    with open(out, 'wb') as f:
        f.write(hdr + pix + bytes(m8) + b''.join(spr))
    print(f'avertissement du debut : {out} ({os.path.getsize(out)} octets, {len(spr)} morceaux)')
    if len(sys.argv) > 4:
        from PIL import Image
        Image.frombytes('RGB', (W, H), bytes(min(255, max(0, int(c + 0.5))) for row in fb for p in row for c in p)).save(sys.argv[4])


if __name__ == '__main__':
    main()
