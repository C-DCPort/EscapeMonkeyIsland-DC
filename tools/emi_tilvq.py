#!/usr/bin/env python3
"""Tuiles des decors (.til) en VQ precalculee pour la Dreamcast (patch tilvq), controlees une par une.

Une tuile de decor 256x256 prend 128 Ko de VRAM en 16 bits, 18 Ko en VQ du PowerVR2. Chaque tuile est encodee
(tools/emi_vq.c), puis relue par la simulation du PVR (tools/emi_vqcheck.py) et comparee a la tuile 16 bits que
la console envoie aujourd'hui (GfxPVR::uploadTile). Seules les tuiles quasi identiques sont gardees ; les autres
restent en 16 bits. Seuils stricts par defaut (decors regardes en permanence) :
  EMI_TILVQ_PSNR (40 dB), EMI_TILVQ_P99 (16 sur 255), EMI_TILVQ_MAX (80 sur 255), aucun texel d'alpha 1 bit change.

  python3 tools/emi_tilvq.py <dossier des donnees> <dossier de sortie> [monkey4-patch.m4b] [dcraw.m4b]

Sortie : <sortie>/tvq/<decor>.tvq (une par .til ayant au moins une tuile retenue), <sortie>/tilvq.lst (arguments
de tools/emi_dc_patch.py), rapport <sortie>/controle/index.html (par decor, puis les tuiles retenues les moins
bonnes et des refusees, en images : reference | VQ simulee | ecart x4). Encodage en parallele (EMI_TILVQ_JOBS,
defaut : tous les coeurs), une fois : les resultats sont repris tant que les outils et les seuils n'ont pas change.

Format .tvq : en-tete 32 octets ('TVQ1', nombre de tuiles uint16, 26 octets nuls), puis par tuile 72 octets :
decalage des donnees (uint32, 0 = tuile laissee en 16 bits), format PvrTex::Fmt (uint8), 3 octets nuls, 16 couples
(indice du texel dans la tuile 256x256 lineaire, valeur 16 bits attendue) que la console verifie avant de prendre
la VQ (sinon : donnees d'un autre .til, la tuile part en 16 bits). Puis les donnees VQ (18432 octets par tuile).
"""
import hashlib, json, os, random, struct, subprocess, sys, zlib
from concurrent.futures import ProcessPoolExecutor
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from emi_m4b import entries
from emi_dcraw import archives
import emi_vqcheck as vc

PSNR_MIN = float(os.environ.get('EMI_TILVQ_PSNR', '40'))
P99_MAX = float(os.environ.get('EMI_TILVQ_P99', '16'))
MAX_MAX = float(os.environ.get('EMI_TILVQ_MAX', '80'))
# a changer si la preparation des tuiles (lecture des .til, conversion 16 bits, empreinte) ou les mesures changent
CACHE_REV = 'tuiles-1'
SPLIT = os.environ.get('EMI_TILVQ_SPLIT', '1') != '0'
TILE = 256
VQ_BYTES = 2048 + TILE * TILE // 4
ENTRY = 72


def read_u(path, off, size):
    with open(path, 'rb') as f:
        f.seek(off)
        b = f.read(size)
    return zlib.decompress(b, 16 + zlib.MAX_WBITS) if b[:3] == b'\x1f\x8b\x08' else b


def til_tiles(b):
    """[(RGBA 256x256 8 bits comme les recoit GfxPVR::uploadTile, format 16 bits, octets de texels utiles)]
    (BitmapData::loadTile, patch dcraw : tuile dans un tampon 256x256 mis a zero si le .til est plus petit)"""
    bmo, nc, nl, nv = struct.unpack_from('<IIII', b, 4)
    p = 20 + 16 + nc * 16 + nl * 8 + nv * 12 + 16
    ni = struct.unpack_from('<I', b, p)[0]
    bpp = struct.unpack_from('<I', b, p + 20)[0]
    fw, fh = struct.unpack_from('<II', b, bmo + 128)
    by = bpp // 8
    if by not in (2, 4) or fw <= 0 or fh <= 0:
        return None
    out = []
    pos = bmo + 128
    for _ in range(ni):
        pos += 8
        rgba = bytearray(TILE * TILE * 4)
        w, h = min(fw, TILE), min(fh, TILE)
        for y in range(h):
            row = b[pos + y * fw * by:pos + y * fw * by + w * by]
            o = y * TILE * 4
            if by == 4:
                rgba[o:o + w * 4] = row   # octets R, G, B, A (createFormatRGBA32)
            else:
                for x in range(w):
                    v = row[2 * x] | (row[2 * x + 1] << 8)   # A1 B5 G5 R5, R en bits bas
                    rgba[o + 4 * x:o + 4 * x + 4] = bytes(((v & 31) << 3, ((v >> 5) & 31) << 3, ((v >> 10) & 31) << 3,
                                                           255 if v >> 15 else 0))
        pos += fw * fh * by
        if by == 2:
            fmt = 0
        else:
            # GfxPVR::uploadTile : ARGB4444 si un alpha intermediaire, sinon ARGB1555 (tuile 256x256 entiere)
            fmt = 2 if any(8 < a < 247 for a in rgba[3::4]) else 0
        out.append((bytes(rgba), fmt, w, h))
    return out


def work(args):
    """encode et controle une tuile (processus a part) -> (cle, mesures, refus, donnees VQ ou None)"""
    key, enc, rgba, fmt = args
    r = subprocess.run([enc, str(TILE), str(TILE), str(fmt)], input=rgba, capture_output=True)
    if r.returncode or len(r.stdout) != 32 + VQ_BYTES:
        return key, None, ['encodeur en echec'], None
    _, _, _, _, vq16 = vc.decode_pvq(r.stdout)
    m = vc.compare(vc.reference(rgba, fmt), vq16, fmt)
    return key, m, None, r.stdout[32:]


SUB = 128                                   # essai de decoupage : 4 textures VQ 128x128 par tuile
SUB_BYTES = 2048 + SUB * SUB // 4           # 6 Ko chacune, 24 Ko par tuile (contre 18 Ko en VQ 256, 128 Ko en 16 bits)


def work_split(args):
    """simulation seule (le moteur ne le fait pas encore) : la tuile en 4 textures VQ 128x128, chacune avec son
    dictionnaire de 256 motifs -> (cle, mesures sur la tuile recomposee, refus, 4 x donnees VQ ou None)"""
    key, enc, rgba, fmt = args
    full = [0] * (TILE * TILE)
    blobs = b''
    for sy in range(0, TILE, SUB):
        for sx in range(0, TILE, SUB):
            sub = b''.join(rgba[4 * ((sy + y) * TILE + sx):4 * ((sy + y) * TILE + sx + SUB)] for y in range(SUB))
            r = subprocess.run([enc, str(SUB), str(SUB), str(fmt)], input=sub, capture_output=True)
            if r.returncode or len(r.stdout) != 32 + SUB_BYTES:
                return key, None, ['encodeur en echec (4x128)'], None
            v = vc.decode_pvq(r.stdout)[4]
            for y in range(SUB):
                full[(sy + y) * TILE + sx:(sy + y) * TILE + sx + SUB] = v[y * SUB:(y + 1) * SUB]
            blobs += r.stdout[32:]
    return key, vc.compare(vc.reference(rgba, fmt), full, fmt), None, blobs


def split_vq16(vqdir, key, fmt):
    """tuile 256x256 recomposee depuis les 4 textures 128x128 en cache (images du rapport)"""
    b = open(os.path.join(vqdir, key + '.s4'), 'rb').read()
    full = [0] * (TILE * TILE)
    for q, (sy, sx) in enumerate(((0, 0), (0, SUB), (SUB, 0), (SUB, SUB))):
        v = vc.decode_pvq(b'PVQ1' + struct.pack('<HHBB', SUB, SUB, fmt, 1) + b'\0' * 22
                          + b[q * SUB_BYTES:(q + 1) * SUB_BYTES])[4]
        for y in range(SUB):
            full[(sy + y) * TILE + sx:(sy + y) * TILE + sx + SUB] = v[y * SUB:(y + 1) * SUB]
    return full


def verdict(m):
    bad = []
    if m['psnr'] < PSNR_MIN: bad.append(f"PSNR {m['psnr']:.1f} < {PSNR_MIN:g}")
    if m['p99'] > P99_MAX: bad.append(f"99e centile {m['p99']:.0f} > {P99_MAX:g}")
    if m['max'] > MAX_MAX: bad.append(f"ecart max {m['max']:.0f} > {MAX_MAX:g}")
    if m['alpha'] > 0: bad.append(f"alpha change {m['alpha']:.3f} %")
    return bad


def samples(rgba, fmt, w, h, seed):
    """16 texels de controle (indice lineaire, valeur 16 bits que la console calcule) dans la partie utile"""
    rnd = random.Random(seed)
    out = []
    for _ in range(16):
        i = rnd.randrange(h) * TILE + rnd.randrange(w)
        p = rgba[4 * i:4 * i + 4]
        out.append((i, vc.to16(p[0], p[1], p[2], p[3], fmt)))
    return out


def main():
    if len(sys.argv) not in (3, 4, 5):
        raise SystemExit(__doc__)
    data, out = sys.argv[1], sys.argv[2]
    here = os.path.dirname(os.path.abspath(__file__))
    os.makedirs(out, exist_ok=True)
    src = os.path.join(here, 'emi_vq.c')
    enc = os.path.join(out, 'emi_vq')
    if not os.path.exists(enc) or os.path.getmtime(enc) < os.path.getmtime(src):
        subprocess.check_call(['cc', '-O2', '-o', enc, src, '-lm'])
    # cache des mesures : encodeur, controle et preparation des tuiles (CACHE_REV), pas ce script entier (un seuil
    # change faisait tout reencoder : builds du 30/11)
    ver = hashlib.sha1(b''.join(open(os.path.join(here, f), 'rb').read()
                                for f in ('emi_vq.c', 'emi_vqcheck.py')) + CACHE_REV.encode()).hexdigest()[:12]
    cache_path = os.path.join(out, 'tilvq_cache.json')   # mesures par tuile (empreinte des pixels)
    cache = {}
    if os.path.exists(cache_path):
        try:
            c = json.load(open(cache_path))
            if c.get('ver') == ver:
                cache = c['tiles']
        except (ValueError, KeyError):
            cache = {}
    vqdir = os.path.join(out, 'vqdata')
    os.makedirs(vqdir, exist_ok=True)
    # archives dans l'ordre du moteur : monkey4-patch.m4b, dcraw.m4b (tuiles reellement lues : decors PS2...), autres
    arcs = [a for a in sys.argv[3:5] if a and os.path.exists(a)] + [os.path.join(data, a) for a in archives(data)]
    where = {}
    for a in arcs:
        try:
            ents = entries(a)
        except (ValueError, OSError) as e:
            print(f'{os.path.basename(a)} : ignore ({e})')
            continue
        for name, off, size in ents:
            k = name.lower()
            if k.endswith('.til') and k not in where:
                where[k] = (a, off, size)
    # rien de change (archives, outils, seuils) : liste et rapport precedents repris tels quels
    stamp = hashlib.sha1((ver + repr((PSNR_MIN, P99_MAX, MAX_MAX, os.environ.get('EMI_TILVQ_ZOOM', 'luc_,lua_'), SPLIT, 3)) + ''.join(
        f'{a}:{os.path.getsize(a)}:{os.path.getmtime(a)};' for a in arcs)).encode()).hexdigest()
    stamp_path = os.path.join(out, 'tilvq.stamp')
    if os.path.exists(stamp_path) and open(stamp_path).read().strip() == stamp and os.path.exists(os.path.join(out, 'tilvq.lst')):
        print(open(os.path.join(out, 'tilvq.resume')).read().strip() if os.path.exists(os.path.join(out, 'tilvq.resume')) else
              'tuiles de decor en VQ : reprises du build precedent')
        return
    tdir = os.path.join(out, 'tvq')
    os.makedirs(tdir, exist_ok=True)
    for f in os.listdir(tdir):
        os.remove(os.path.join(tdir, f))
    n = int(os.environ.get('EMI_TILVQ_JOBS', '0')) or os.cpu_count() or 1
    todo = 0
    lst, per, rows = [], [], []   # rows : (til, indice, cle, format, mesures, refus) ; pixels relus pour les images
    ntot = nok = 0
    # un decor a la fois (pixels de toutes les tuiles du jeu : ~700 Mo en RAM sinon)
    with ProcessPoolExecutor(max_workers=n) as ex:
        for ti, til in enumerate(sorted(where)):
            t = til_tiles(read_u(*where[til]))
            if not t:
                continue
            tl = [(hashlib.sha1(rgba + bytes([fmt])).hexdigest()[:20], fmt, w, h, rgba) for rgba, fmt, w, h in t]
            jobs = {k: (k, enc, rgba, fmt) for k, fmt, w, h, rgba in tl
                    if k not in cache or ('err' not in cache[k] and not os.path.exists(os.path.join(vqdir, k + '.vq')))}
            if jobs and not todo:
                print(f'tuiles de decor en VQ : encodage et controle ({n} processus, ~1 s par tuile et par processus ; '
                      'fait une fois, repris ensuite)...')
            for key, m, err, vq in ex.map(work, jobs.values()):
                if vq:
                    open(os.path.join(vqdir, key + '.vq'), 'wb').write(vq)
                cache[key] = m if m else {'err': err}
            if SPLIT:
                sj = {k: (k, enc, rgba, fmt) for k, fmt, w, h, rgba in tl
                      if k + ':s4' not in cache or ('err' not in cache[k + ':s4']
                                                    and not os.path.exists(os.path.join(vqdir, k + '.s4')))}
                if sj and not todo and not jobs:
                    print(f'tuiles de decor : simulation du decoupage en 4 VQ 128x128 ({n} processus ; fait une fois, '
                          'repris ensuite ; EMI_TILVQ_SPLIT=0 pour s\'en passer)...')
                for key, m, err, vq in ex.map(work_split, sj.values()):
                    if vq:
                        open(os.path.join(vqdir, key + '.s4'), 'wb').write(vq)
                    cache[key + ':s4'] = m if m else {'err': err}
                jobs = dict(jobs, **{k + ':s4': v for k, v in sj.items()})
            todo += len(jobs)
            if jobs and (ti % 20 == 0):
                json.dump({'ver': ver, 'tiles': cache}, open(cache_path, 'w'))
                print(f'  {ti + 1}/{len(where)} decors, {todo} tuiles encodees')
            table, blobs, ok = b'', b'', 0
            off = 32 + ENTRY * len(tl)
            for i, (key, fmt, w, h, rgba) in enumerate(tl):
                m = cache.get(key, {'err': ['absent']})
                bad = m['err'] if 'err' in m else verdict(m)
                ntot += 1
                rows.append((til, i, key, fmt, m, bad))
                if bad:
                    table += b'\0' * ENTRY
                    continue
                ok += 1
                ent = struct.pack('<IB3x', off + len(blobs), fmt)
                for idx, val in samples(rgba, fmt, w, h, key):
                    ent += struct.pack('<HH', idx, val)
                table += ent
                blobs += open(os.path.join(vqdir, key + '.vq'), 'rb').read()
            nok += ok
            per.append((til, ok, len(tl)))
            if ok:
                name = til[:-4] + '.tvq'
                path = os.path.join(tdir, name.replace('/', '_'))
                open(path, 'wb').write(b'TVQ1' + struct.pack('<H', len(tl)) + b'\0' * 26 + table + blobs)
                lst.append(f'{path}={name}')
    json.dump({'ver': ver, 'tiles': cache}, open(cache_path, 'w'))
    with open(os.path.join(out, 'tilvq.lst'), 'w') as l:
        l.write('\n'.join(lst) + ('\n' if lst else ''))
    # rapport : par decor, puis images (retenues les moins bonnes, refusees les plus proches du seuil)
    rdir = os.path.join(out, 'controle')
    os.makedirs(rdir, exist_ok=True)
    for f in os.listdir(rdir):
        os.remove(os.path.join(rdir, f))
    okr = sorted((r for r in rows if not r[5] and 'psnr' in r[4]), key=lambda r: r[4]['psnr'])
    kor = sorted((r for r in rows if r[5] and 'psnr' in r[4]), key=lambda r: -r[4]['psnr'])
    shown = okr[:60] + kor[:20]
    html = ['<!doctype html><meta charset="utf-8"><title>Controle VQ des decors</title>',
            '<style>body{font:14px sans-serif;background:#222;color:#ddd}td{padding:3px 10px;vertical-align:top}'
            '.ko{color:#f77}img{image-rendering:pixelated;max-width:100%}</style>',
            f'<h1>Decors : {nok} tuiles en VQ sur {ntot} ({ntot - nok} restent en 16 bits)</h1>',
            f'<p>Seuils : PSNR &ge; {PSNR_MIN:g} dB, 99e centile &le; {P99_MAX:g}, ecart max &le; {MAX_MAX:g}, aucun '
            'alpha change. Images : reference 16 bits de la console | VQ simulee | ecart x4.</p>',
            '<h2>Par decor</h2><table>']
    html += [f'<tr><td>{t}</td><td>{o}/{k} tuiles en VQ</td></tr>' for t, o, k in per]
    html.append('</table><h2>Tuiles retenues les moins bonnes, puis refusees les plus proches du seuil</h2><table>')
    for til, i, key, fmt, m, bad in shown:
        rgba = til_tiles(read_u(*where[til]))[i][0]
        img = f'{til.replace("/", "_")[:-4]}_{i}.png'
        _, _, _, _, vq16 = vc.decode_pvq(b'PVQ1' + struct.pack('<HHBB', TILE, TILE, fmt, 1) + b'\0' * 22
                                         + open(os.path.join(vqdir, key + '.vq'), 'rb').read())
        vc.side_by_side(os.path.join(rdir, img), TILE, TILE, vc.reference(rgba, fmt), vq16, fmt)
        cls = ' class="ko"' if bad else ''
        html.append(f'<tr><td{cls}>{til} tuile {i}<br>PSNR {m["psnr"]:.1f} dB, 99e centile {m["p99"]:.0f}, '
                    f'max {m["max"]:.0f}' + (f'<br>REFUSEE : {"; ".join(bad)}' if bad else '')
                    + f'</td><td><img src="{img}"></td></tr>')
    html.append('</table>')
    # zoom sur un groupe de decors (EMI_TILVQ_ZOOM, prefixes separes par des virgules ; Lucre par defaut) : ce que
    # chaque reglage ferait passer, mesures de chaque tuile, images des refusees les plus proches
    zoom = tuple(z for z in os.environ.get('EMI_TILVQ_ZOOM', 'luc_,lua_').lower().split(',') if z)
    zr = [r for r in rows if 'psnr' in r[4] and r[0].startswith(zoom)]
    meas = [r for r in rows if 'psnr' in r[4]]
    if zr:
        def passes(m, ps, p9, mx):
            return m['psnr'] >= ps and m['p99'] <= p9 and m['max'] <= mx and m['alpha'] <= 0
        grid = [(PSNR_MIN, P99_MAX, MAX_MAX), (38, 16, 96), (38, 20, 128), (36, 24, 128), (35, 24, 255),
                (34, 32, 255), (32, 32, 255), (30, 40, 255)]
        s4 = lambda r: cache.get(r[2] + ':s4', {})
        html.append(f'<h2>Zoom {", ".join(zoom)} : {len(zr)} tuiles</h2><p>Tuiles qui passeraient selon le reglage '
                    '(alpha toujours interdit). Ligne 1 : reglage actuel. Colonnes 4x128 : simulation du decoupage de '
                    'chaque tuile en 4 textures VQ 128x128.</p><table><tr><td>PSNR min</td>'
                    '<td>99e centile max</td><td>ecart max</td><td>zoom</td><td>tous les decors</td>'
                    + ('<td>zoom 4x128</td><td>tous 4x128</td>' if SPLIT else '') + '</tr>')
        for ps, p9, mx in grid:
            a = sum(passes(r[4], ps, p9, mx) for r in zr)
            b = sum(passes(r[4], ps, p9, mx) for r in meas)
            c = sum('psnr' in s4(r) and passes(s4(r), ps, p9, mx) for r in zr)
            d = sum('psnr' in s4(r) and passes(s4(r), ps, p9, mx) for r in meas)
            html.append(f'<tr><td>{ps:g}</td><td>{p9:g}</td><td>{mx:g}</td><td>{a}/{len(zr)}</td><td>{b}/{ntot}</td>'
                        + (f'<td>{c}/{len(zr)}</td><td>{d}/{ntot}</td>' if SPLIT else '') + '</tr>')
        html.append('</table><table><tr><td>tuile</td><td>PSNR</td><td>99e c.</td><td>max</td><td>alpha</td><td>format</td>'
                    + ('<td>4x128 : PSNR</td><td>99e c.</td><td>max</td><td>alpha</td>' if SPLIT else '') + '</tr>')
        for r in sorted(zr, key=lambda r: (r[0], r[1])):
            til, i, key, fmt, m, bad = r
            cls = ' class="ko"' if bad else ''
            q = s4(r)
            sp = ''
            if SPLIT and 'psnr' in q:
                c2 = ' class="ko"' if verdict(q) else ''
                sp = (f'<td{c2}>{q["psnr"]:.1f}</td><td{c2}>{q["p99"]:.0f}</td><td{c2}>{q["max"]:.0f}</td>'
                      f'<td{c2}>{q["alpha"]:.2f}</td>')
            html.append(f'<tr><td{cls}>{til} {i}</td><td>{m["psnr"]:.1f}</td><td>{m["p99"]:.0f}</td><td>{m["max"]:.0f}'
                        f'</td><td>{m["alpha"]:.2f}</td><td>{"4444" if fmt == 2 else "1555"}</td>{sp}</tr>')
        html.append('</table><h3>Refusees les plus proches (zoom)</h3><table>')
        for til, i, key, fmt, m, bad in sorted((r for r in zr if r[5]), key=lambda r: -r[4]['psnr'])[:30]:
            rgba = til_tiles(read_u(*where[til]))[i][0]
            img = f'z_{til.replace("/", "_")[:-4]}_{i}.png'
            _, _, _, _, vq16 = vc.decode_pvq(b'PVQ1' + struct.pack('<HHBB', TILE, TILE, fmt, 1) + b'\0' * 22
                                             + open(os.path.join(vqdir, key + '.vq'), 'rb').read())
            vc.side_by_side(os.path.join(rdir, img), TILE, TILE, vc.reference(rgba, fmt), vq16, fmt)
            html.append(f'<tr><td class="ko">{til} tuile {i}<br>PSNR {m["psnr"]:.1f} dB, 99e centile {m["p99"]:.0f}, '
                        f'max {m["max"]:.0f}<br>{"; ".join(bad)}</td><td><img src="{img}"></td></tr>')
        html.append('</table>')
        if SPLIT:
            # 4x128 : refusees en VQ 256 qui passeraient decoupees, les moins bonnes d'abord (juger le seuil a l'oeil)
            cand = sorted((r for r in zr if r[5] and 'psnr' in s4(r) and not verdict(s4(r))),
                          key=lambda r: s4(r)['psnr'])
            html.append(f'<h3>Decoupage 4x128 (simulation) : {len(cand)} tuiles du zoom refusees en VQ 256 passeraient '
                        'aux seuils actuels ; les moins bonnes (reference | 4 VQ 128x128 | ecart x4)</h3><table>')
            for r in cand[:30]:
                til, i, key, fmt, m, bad = r
                q = s4(r)
                rgba = til_tiles(read_u(*where[til]))[i][0]
                img = f's4_{til.replace("/", "_")[:-4]}_{i}.png'
                vc.side_by_side(os.path.join(rdir, img), TILE, TILE, vc.reference(rgba, fmt), split_vq16(vqdir, key, fmt), fmt)
                html.append(f'<tr><td>{til} tuile {i}<br>4x128 : PSNR {q["psnr"]:.1f} dB, 99e centile {q["p99"]:.0f}, '
                            f'max {q["max"]:.0f}<br>(VQ 256 : PSNR {m["psnr"]:.1f}, 99e c. {m["p99"]:.0f}, max {m["max"]:.0f})'
                            f'</td><td><img src="{img}"></td></tr>')
            html.append('</table>')
    if SPLIT:
        # bilan : 256 si elle passe, sinon 4x128 si elle passe, sinon 16 bits
        n4 = sum(1 for r in meas if r[5] and 'psnr' in cache.get(r[2] + ':s4', {}) and not verdict(cache[r[2] + ':s4']))
        kb_now = nok * VQ_BYTES + (ntot - nok) * TILE * TILE * 2
        kb_mix = nok * VQ_BYTES + n4 * 4 * SUB_BYTES + (ntot - nok - n4) * TILE * TILE * 2
        split_line = (f'decoupage 4x128 (simulation) : {n4} tuiles refusees en VQ 256 passeraient aux memes seuils ; '
                      f'decor entier {kb_now // 1024} Ko -> {kb_mix // 1024} Ko')
        html.insert(4, f'<p><b>{split_line}</b> (voir le zoom).</p>')
    with open(os.path.join(rdir, 'mesures.csv'), 'w') as f:
        f.write('decor;tuile;psnr;p99;max;alpha;format;retenue;psnr_4x128;p99_4x128;max_4x128;alpha_4x128\n')
        for til, i, key, fmt, m, bad in rows:
            if 'psnr' in m:
                q = cache.get(key + ':s4', {})
                sq = f';{q["psnr"]:.2f};{q["p99"]:.0f};{q["max"]:.0f};{q["alpha"]:.3f}' if 'psnr' in q else ';;;;'
                f.write(f'{til};{i};{m["psnr"]:.2f};{m["p99"]:.0f};{m["max"]:.0f};{m["alpha"]:.3f};{fmt};{0 if bad else 1}{sq}\n')
    open(os.path.join(rdir, 'index.html'), 'w', encoding='utf-8').write('\n'.join(html))
    resume = (f'tuiles de decor en VQ : {nok} sur {ntot} retenues ({len(lst)} decors), '
              f'{nok * (TILE * TILE * 2 - VQ_BYTES) // 1024} Ko de VRAM de moins si toutes chargees ; '
              f'rapport : {os.path.join(rdir, "index.html")}')
    if SPLIT:
        resume += '\n' + split_line
    open(os.path.join(out, 'tilvq.resume'), 'w').write(resume + '\n')
    open(stamp_path, 'w').write(stamp + '\n')
    print(resume)


if __name__ == '__main__':
    main()
