#!/usr/bin/env python3
"""Controle des textures VQ avant la console (patch animvq) : simulation du PowerVR2 sur PC.

Chaque .pvq est relu comme le ferait le PVR : pour un texel (x, y), adresse twiddled de la texture (bits de y et de
x entrelaces, y en poids faible, puis les bits restants du cote le plus long), indice = octet a adresse / 4 dans la
table des indices, texel = adresse % 4 dans l'entree du dictionnaire. Ce decodeur part de la regle d'adressage du
materiel, pas de l'encodeur (tools/emi_vq.c range les blocs autrement) : une erreur de disposition se voit ici.

L'image obtenue est comparee a celle que la console afficherait sans VQ (TGA converti en 16 bits par
GfxPVR::createTexture, composantes etendues comme le PVR : 5 bits -> 8 par recopie des bits forts). Couleurs
ponderees par l'alpha (un texel transparent ne se voit pas). Mesures : PSNR (dB), ecart au 99e centile et ecart
maximal (sur 255), texels dont l'alpha 1 bit change. Une texture sous les seuils n'est pas mise sur le disque :
le jeu prend alors le TGA, comme avant.

Utilise par tools/emi_animvq.py ; seul :  python3 tools/emi_vqcheck.py <fichier.pvq> <image.tga>
Seuils : EMI_VQ_PSNR (defaut 30 dB), EMI_VQ_P99 (defaut 40), EMI_VQ_ALPHA (defaut 0,5 % de texels d'alpha change).
"""
import math, os, struct, sys, zlib

PSNR_MIN = float(os.environ.get('EMI_VQ_PSNR', '30'))
P99_MAX = float(os.environ.get('EMI_VQ_P99', '40'))
ALPHA_MAX = float(os.environ.get('EMI_VQ_ALPHA', '0.5'))

_addr_cache = {}


def twiddle_addr(x, y, w, h):
    """Adresse (en texels) de (x, y) dans une texture twiddled w x h du PVR (puissances de 2)."""
    m = min(w, h)
    n = m.bit_length() - 1
    a = 0
    for i in range(n):
        a |= ((y >> i) & 1) << (2 * i) | ((x >> i) & 1) << (2 * i + 1)
    if w > h:
        a |= (x >> n) << (2 * n)
    elif h > w:
        a |= (y >> n) << (2 * n)
    return a


def addr_table(w, h):
    k = (w, h)
    if k not in _addr_cache:
        _addr_cache[k] = [twiddle_addr(x, y, w, h) for y in range(h) for x in range(w)]
    return _addr_cache[k]


def expand(v, fmt):
    """texel 16 bits -> (R, G, B, A) 0..255, extension par recopie des bits forts (comme le PVR)"""
    e5 = lambda c: (c << 3) | (c >> 2)
    if fmt == 1:
        g = (v >> 5) & 63
        return (e5(v >> 11), (g << 2) | (g >> 4), e5(v & 31), 255)
    if fmt == 2:
        return (((v >> 8) & 15) * 17, ((v >> 4) & 15) * 17, (v & 15) * 17, (v >> 12) * 17)
    return (e5((v >> 10) & 31), e5((v >> 5) & 31), e5(v & 31), 255 if v >> 15 else 0)


def to16(r, g, b, a, fmt):
    """dc/gfx_pvr/pvr_tex.h (troncature), comme GfxPVR::createTexture"""
    if fmt == 1:
        return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
    if fmt == 2:
        return ((a >> 4) << 12) | ((r >> 4) << 8) | ((g >> 4) << 4) | (b >> 4)
    return ((a >= 128) << 15) | ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3)


def decode_pvq(b):
    """(w, h, fmt, alpha, texels 16 bits lignes de haut en bas) lus comme le PVR"""
    if b[:4] != b'PVQ1':
        raise ValueError('pas un .pvq')
    w, h, fmt, alpha = struct.unpack_from('<HHBB', b, 4)
    if len(b) != 32 + 2048 + w * h // 4:
        raise ValueError('taille du .pvq')
    cb = struct.unpack_from('<1024H', b, 32)
    idx = b[32 + 2048:]
    tab = addr_table(w, h)
    return w, h, fmt, alpha, [cb[4 * idx[a >> 2] + (a & 3)] for a in tab]


def reference(rgba, fmt):
    return [to16(rgba[i], rgba[i + 1], rgba[i + 2], rgba[i + 3], fmt) for i in range(0, len(rgba), 4)]


def compare(ref16, vq16, fmt):
    """mesures entre la texture 16 bits de la console et la VQ decodee"""
    n = len(ref16)
    se = 0
    errs = []
    aflip = 0
    for r, q in zip(ref16, vq16):
        if r == q:
            errs.append(0)
            continue
        a, b = expand(r, fmt), expand(q, fmt)
        if fmt == 0 and (r >> 15) != (q >> 15):
            aflip += 1
        # couleurs ponderees par l'alpha (premultipliees), plus l'alpha
        pa = [a[c] * a[3] / 255.0 for c in range(3)] + [a[3]]
        pb = [b[c] * b[3] / 255.0 for c in range(3)] + [b[3]]
        d = [abs(x - y) for x, y in zip(pa, pb)]
        se += sum(x * x for x in d)
        errs.append(max(d))
    mse = se / (n * 4)
    psnr = 99.0 if mse == 0 else 10 * math.log10(255 * 255 / mse)
    errs.sort()
    p99 = errs[min(n - 1, int(n * 0.99))]
    return {'psnr': psnr, 'p99': p99, 'max': errs[-1], 'alpha': 100.0 * aflip / n}


def verdict(m):
    bad = []
    if m['psnr'] < PSNR_MIN: bad.append(f"PSNR {m['psnr']:.1f} < {PSNR_MIN:g}")
    if m['p99'] > P99_MAX: bad.append(f"99e centile {m['p99']:.0f} > {P99_MAX:g}")
    if m['alpha'] > ALPHA_MAX: bad.append(f"alpha change {m['alpha']:.2f} % > {ALPHA_MAX:g} %")
    return bad


def png(path, w, h, rows_rgba):
    """PNG RGBA 8 bits (rows_rgba : liste de lignes de bytes)"""
    raw = b''.join(b'\0' + r for r in rows_rgba)
    ch = lambda t, d: struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n' + ch(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0))
                + ch(b'IDAT', zlib.compress(raw, 6)) + ch(b'IEND', b''))


def side_by_side(path, w, h, ref16, vq16, fmt):
    """reference | VQ | ecart x4, sur damier (alpha visible), agrandi x2"""
    s = 2
    W = (3 * w + 8) * s
    rows = []
    for y in range(h):
        row = bytearray()
        for part in range(3):
            for x in range(w):
                i = y * w + x
                a, b = expand(ref16[i], fmt), expand(vq16[i], fmt)
                bg = 160 if ((x >> 3) + (y >> 3)) & 1 else 96
                if part < 2:
                    p = a if part == 0 else b
                    al = p[3] / 255.0
                    px = bytes(int(p[c] * al + bg * (1 - al)) for c in range(3)) + b'\xff'
                else:
                    d = min(255, 4 * max(abs(a[c] * a[3] - b[c] * b[3]) // 255 for c in range(3)) + 4 * abs(a[3] - b[3]))
                    px = bytes((d, d, d, 255))
                row += px * s
            if part < 2:
                row += b'\x30\x30\x30\xff' * 4 * s
        for _ in range(s):
            rows.append(bytes(row))
    png(path, W, h * s, rows)


def report(path, entries):
    """page HTML : (nom, mesures, refus, image) les moins bons en premier"""
    out = ['<!doctype html><meta charset="utf-8"><title>Controle VQ</title>',
           '<style>body{font:14px sans-serif;background:#222;color:#ddd}td{padding:4px 10px;vertical-align:top}'
           '.ko{color:#f77}img{image-rendering:pixelated}</style>',
           f'<h1>Textures VQ : {len(entries)} controlees, {sum(1 for e in entries if e[2])} refusees</h1>',
           f'<p>Seuils : PSNR &ge; {PSNR_MIN:g} dB, 99e centile &le; {P99_MAX:g}, alpha change &le; {ALPHA_MAX:g} %. '
           'Images : reference 16 bits de la console | VQ simulee | ecart x4.</p><table>']
    for name, m, bad, img in entries:
        cls = ' class="ko"' if bad else ''
        out.append(f'<tr><td{cls}>{name}<br>PSNR {m["psnr"]:.1f} dB, 99e centile {m["p99"]:.0f}, max {m["max"]:.0f}, '
                   f'alpha {m["alpha"]:.2f} %' + (f'<br>REFUSEE : {"; ".join(bad)}' if bad else '') + '</td>'
                   + (f'<td><img src="{img}"></td>' if img else '<td></td>') + '</tr>')
    out.append('</table>')
    with open(path, 'w', encoding='utf-8') as f:
        f.write('\n'.join(out))


def main():
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    from emi_animvq import tga_rgba, pvr_fmt
    w, h, fmt, alpha, vq = decode_pvq(open(sys.argv[1], 'rb').read())
    tw, th, bpp, rgba = tga_rgba(open(sys.argv[2], 'rb').read())
    if (tw, th) != (w, h) or pvr_fmt(bpp, rgba) != fmt:
        raise SystemExit('TGA et .pvq differents (taille ou format)')
    ref = reference(rgba, fmt)
    m = compare(ref, vq, fmt)
    bad = verdict(m)
    print(f"PSNR {m['psnr']:.1f} dB, 99e centile {m['p99']:.0f}, max {m['max']:.0f}, alpha {m['alpha']:.2f} % : "
          + ('REFUSEE (' + '; '.join(bad) + ')' if bad else 'acceptee'))
    side_by_side(os.path.splitext(sys.argv[1])[0] + '_cmp.png', w, h, ref, vq, fmt)


if __name__ == '__main__':
    main()
