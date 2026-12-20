#!/usr/bin/env python3
"""Textures des materiaux animes en VQ precalculee pour la Dreamcast (patch animvq).

Les materiaux animes (.sur de 8 images ou plus : reflets et sillages de l'eau, fontaines...) gardent toutes leurs
images en VRAM. En VQ du PowerVR2, une 128x128 tient en 6 Ko (2 Ko de dictionnaire + 4 Ko d'indices) au lieu de
32 Ko en 16 bits (8 Ko a mi-resolution, patch texhalf). Material::select (scummvm-emi-animvq.patch) cherche
<nom>.pvq a cote du .tga et le charge tel quel ; sans lui, le TGA sert comme avant (mi-resolution).

  python3 tools/emi_animvq.py <dossier des donnees> <dossier de sortie> [monkey4-patch.m4b]

Ecrit <sortie>/pvq/<nom>.pvq (memes dossiers que le .tga) et <sortie>/animvq.lst (une ligne "fichier=nom" par
texture, arguments de tools/emi_dc_patch.py). Textures retenues : effets (fx/), cotes puissances de 2 de 8 a 1024,
64x64 texels au moins (en dessous, le dictionnaire de 2 Ko annule le gain), TGA 24 ou 32 bits. Chaque texture est
controlee par tools/emi_vqcheck.py (simulation du PVR, comparee a la texture 16 bits sans VQ) : sous les seuils, elle
reste en TGA. Rapport avec images : <sortie>/controle/index.html. Encodeur : tools/emi_vq.c (compile ici).
Les .pvq deja faits sont repris tant que l'encodeur et ce script n'ont pas change.
"""
import hashlib, os, re, struct, subprocess, sys, zlib
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from emi_m4b import entries
from emi_dcraw import archives

MIN_FRAMES = 8     # meme seuil que Material::select (patch animvq / texhalf)
MIN_SIDE = 64


def read_u(f, off, size):
    f.seek(off)
    b = f.read(size)
    return zlib.decompress(b, 16 + zlib.MAX_WBITS) if b[:3] == b'\x1f\x8b\x08' else b


def tga_rgba(b):
    """(largeur, hauteur, octets par pixel du TGA, pixels RGBA lignes de haut en bas) ; None si format non gere.
    Comme image/tga.cpp de ScummVM pour les types 2 et 10 (vraies couleurs, brut ou RLE) en 24 ou 32 bits."""
    idlen, cmtype, itype = b[0], b[1], b[2]
    cmlen, cmbits = struct.unpack_from('<H', b, 5)[0], b[7]
    w, h, depth, desc = struct.unpack_from('<HHBB', b, 12)
    if itype not in (2, 10) or depth not in (24, 32) or cmtype:
        return None
    bpp = depth // 8
    p = 18 + idlen + (cmlen * ((cmbits + 7) // 8) if cmtype else 0)
    n = w * h
    if itype == 2:
        raw = b[p:p + n * bpp]
    else:
        out = bytearray()
        while len(out) < n * bpp:
            c = b[p]; p += 1
            k = (c & 0x7f) + 1
            if c & 0x80:
                out += b[p:p + bpp] * k; p += bpp
            else:
                out += b[p:p + k * bpp]; p += k * bpp
        raw = bytes(out[:n * bpp])
    if len(raw) != n * bpp:
        return None
    rows = [raw[y * w * bpp:(y + 1) * w * bpp] for y in range(h)]
    if not desc & 0x20:   # origine en bas : lignes retournees (comme ScummVM)
        rows.reverse()
    rgba = bytearray(n * 4)
    o = 0
    for r in rows:
        for x in range(w):
            q = x * bpp
            rgba[o] = r[q + 2]; rgba[o + 1] = r[q + 1]; rgba[o + 2] = r[q]
            rgba[o + 3] = r[q + 3] if bpp == 4 else 255
            o += 4
    return w, h, bpp, bytes(rgba)


def pvr_fmt(bpp, rgba):
    """Format 16 bits choisi par GfxPVR::createTexture : 565 sans alpha, 4444 si alpha intermediaire, sinon 1555."""
    if bpp == 3:
        return 1
    return 2 if any(8 < a < 247 for a in rgba[3::4]) else 0


def main():
    if len(sys.argv) not in (3, 4):
        raise SystemExit(__doc__)
    data, out = sys.argv[1], sys.argv[2]
    here = os.path.dirname(os.path.abspath(__file__))
    os.makedirs(out, exist_ok=True)
    src = os.path.join(here, 'emi_vq.c')
    enc = os.path.join(out, 'emi_vq')
    if not os.path.exists(enc) or os.path.getmtime(enc) < os.path.getmtime(src):
        subprocess.check_call(['cc', '-O2', '-o', enc, src, '-lm'])
    # version des .pvq : encodeur + ce script (un changement refait tout)
    ver = hashlib.sha1(open(src, 'rb').read() + open(__file__, 'rb').read() + open(os.path.join(here, 'emi_vqcheck.py'), 'rb').read()).hexdigest()[:12]
    pdir = os.path.join(out, 'pvq')
    stamp = os.path.join(out, 'animvq.ver')
    if not os.path.exists(stamp) or open(stamp).read().strip() != ver:
        if os.path.isdir(pdir):
            for r, _, fs in os.walk(pdir):
                for f in fs:
                    os.remove(os.path.join(r, f))
        open(stamp, 'w').write(ver + '\n')
    # archives dans l'ordre du moteur : monkey4-patch.m4b, puis celles de tools/emi_dcraw.py ; le premier l'emporte
    arcs = ([sys.argv[3]] if len(sys.argv) == 4 and sys.argv[3] else []) + [os.path.join(data, a) for a in archives(data)]
    where = {}
    for a in arcs:
        try:
            ents = entries(a)
        except (ValueError, OSError) as e:
            print(f'{os.path.basename(a)} : ignore ({e})')
            continue
        for name, off, size in ents:
            k = name.lower()
            if (k.endswith('.sur') or k.endswith('.tga')) and k not in where:
                where[k] = (a, off, size)
    # materiaux animes : .sur de MIN_FRAMES images ou plus (toutes les lignes tex:, comme MaterialData::initEMI)
    # TextSplitter : lignes coupees sur \r ou \n, commentaires (#) retires, mises en minuscules
    want = set()
    nmat = nsur = 0
    hist = {}
    sample = None
    for k, (a, off, size) in where.items():
        if not k.endswith('.sur'):
            continue
        nsur += 1
        with open(a, 'rb') as f:
            txt = read_u(f, off, size).decode('latin-1', 'replace')
        tex = []
        for line in re.split(r'[\r\n]+', txt):
            line = line.split('#', 1)[0].strip().lower()
            if line.startswith('tex:'):
                tex.append(line[4:].strip().replace('\\', '/'))
        hist[len(tex)] = hist.get(len(tex), 0) + 1
        if sample is None:
            sample = (k, txt[:160])
        if len(tex) >= MIN_FRAMES:
            nmat += 1
            want.update(t for t in tex if not t.startswith('specialty') and t.endswith('.tga'))
    import json
    import emi_vqcheck as vc
    lst, skip = [], {}
    tot16 = totvq = 0
    checked = []   # (nom, mesures, refus, chemin de la paire de .pvq / pixels de reference)
    for t in sorted(want):
        if not t.startswith('fx/'):
            # props/ (cartes de score, dessins de Guybrush...) : images qu'on regarde de pres, pas des effets
            skip['hors fx/'] = skip.get('hors fx/', 0) + 1
            continue
        if t not in where:
            skip['absente'] = skip.get('absente', 0) + 1
            continue
        a, off, size = where[t]
        with open(a, 'rb') as f:
            img = tga_rgba(read_u(f, off, size))
        if not img:
            skip['format TGA'] = skip.get('format TGA', 0) + 1
            continue
        w, h, bpp, rgba = img
        # puissances de 2 de 8 a 1024, au moins 64x64 texels (en dessous, le dictionnaire de 2 Ko annule le gain)
        if w < 8 or h < 8 or w > 1024 or h > 1024 or w & (w - 1) or h & (h - 1) or w * h < MIN_SIDE * MIN_SIDE:
            skip['taille'] = skip.get('taille', 0) + 1
            continue
        fmt = pvr_fmt(bpp, rgba)
        dst = os.path.join(pdir, t[:-4] + '.pvq')
        chk = dst + '.chk'
        if not os.path.exists(dst) or not os.path.exists(chk):
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            r = subprocess.run([enc, str(w), str(h), str(fmt)], input=rgba, capture_output=True)
            if r.returncode or len(r.stdout) != 32 + 2048 + w * h // 4:
                skip['encodeur'] = skip.get('encodeur', 0) + 1
                print(f'{t} : encodeur en echec ({r.stderr.decode(errors="replace").strip()})')
                continue
            open(dst, 'wb').write(r.stdout)
            # controle : decodage comme le PVR, compare a la texture 16 bits que la console aurait sans VQ
            _, _, _, _, vq16 = vc.decode_pvq(r.stdout)
            m = vc.compare(vc.reference(rgba, fmt), vq16, fmt)
            json.dump(m, open(chk, 'w'))
        m = json.load(open(chk))
        bad = vc.verdict(m)
        checked.append((t, m, bad, dst, rgba, fmt, w, h))
        if bad:
            skip['controle VQ'] = skip.get('controle VQ', 0) + 1
            continue
        lst.append(f'{dst}={t[:-4]}.pvq')
        tot16 += w * h * 2
        totvq += 2048 + w * h // 4
    # rapport : refusees et 40 moins bonnes, avec images (reference 16 bits | VQ simulee | ecart x4)
    rdir = os.path.join(out, 'controle')
    os.makedirs(rdir, exist_ok=True)
    for f in os.listdir(rdir):
        os.remove(os.path.join(rdir, f))
    checked.sort(key=lambda c: (not c[2], c[1]['psnr']))
    rows = []
    for i, (t, m, bad, dst, rgba, fmt, w, h) in enumerate(checked):
        imgname = ''
        if bad or i < 40:
            imgname = t.replace('/', '_')[:-4] + '.png'
            _, _, _, _, vq16 = vc.decode_pvq(open(dst, 'rb').read())
            vc.side_by_side(os.path.join(rdir, imgname), w, h, vc.reference(rgba, fmt), vq16, fmt)
        rows.append((t, m, bad, imgname))
    vc.report(os.path.join(rdir, 'index.html'), rows)
    if checked:
        ps = sorted(c[1]['psnr'] for c in checked)
        print(f'controle VQ (simulation du PVR) : {len(checked)} textures, PSNR min {ps[0]:.1f} dB, '
              f'mediane {ps[len(ps) // 2]:.1f} dB, {skip.get("controle VQ", 0)} refusee(s) (le TGA reste) ; '
              f'rapport : {os.path.join(rdir, "index.html")}')
    with open(os.path.join(out, 'animvq.lst'), 'w') as l:
        l.write('\n'.join(lst) + ('\n' if lst else ''))
    if not nmat:
        print(f'aucun materiau anime : {nsur} .sur lus, images par materiau {dict(sorted(hist.items()))}'
              + (f', debut de {sample[0]} : {sample[1]!r}' if sample else ''))
    print(f'textures animees en VQ : {len(lst)} (de {nmat} materiaux de {MIN_FRAMES} images ou plus), '
          f'{tot16 // 1024} Ko en 16 bits -> {totvq // 1024} Ko en VQ'
          + (f' ; ecartees : {", ".join(f"{k} {v}" for k, v in sorted(skip.items()))}' if skip else '')
          )


if __name__ == '__main__':
    main()
