#!/usr/bin/env python3
"""Son des videos : PS2 (.pss, MPEG-2 + PCM Sony "SShd") et PC (Bink .m4b).

  emi_pss.py info  ps2.iso                     -> par video PS2 : format du son, durees son / image
  emi_pss.py wav   ps2.iso NOM [sortie.wav]    -> son d'une video PS2 en WAV (NOM : BANK ou VIDEO/BANK.PSS)
  emi_pss.py wav   fichier.pss [sortie.wav]    -> idem depuis un .pss deja extrait
  emi_pss.py bink  dossier_pc                  -> par video PC (Movies/*.m4b) : images, i/s, duree, son
  emi_pss.py dca   ps2.iso dossier_Movies_PC     -> son de chaque video PS2 en <nom PC>.dca (ADPCM AICA 44,1 kHz
                                                  stereo, tools/emi_adpcm.c, compile au besoin) a cote des .m4b PC

But : savoir si le son PS2 (PCM non compresse) peut remplacer celui des videos PC, a la meme duree.
"""
import os, struct, sys, wave

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))


def pss_parse(data):
    """Demultiplexe un flux MPEG-PS. Rend (entete SShd, octets PCM du flux prive 1, nombre d'images video)."""
    i, n = 0, len(data)
    head, body, pics, tail = None, bytearray(), 0, b''
    while i + 4 <= n:
        if data[i:i + 3] != b'\x00\x00\x01':
            j = data.find(b'\x00\x00\x01', i + 1)
            if j < 0: break
            i = j; continue
        code = data[i + 3]
        if code == 0xB9: break                                 # fin du programme
        if code == 0xBA:                                       # entete de paquet
            if data[i + 4] >> 6 == 1: i += 14 + (data[i + 13] & 7)   # MPEG-2
            else: i += 12                                      # MPEG-1
            continue
        if code < 0xBB: i += 4; continue
        ln = struct.unpack('>H', data[i + 4:i + 6])[0]
        pes = data[i + 6:i + 6 + ln]
        i += 6 + ln
        if code not in (0xBD,) and not 0xE0 <= code <= 0xEF: continue
        if len(pes) >= 3 and pes[0] >> 6 == 2:                 # entete PES MPEG-2
            pay = pes[3 + pes[2]:]
        else:                                                  # MPEG-1 : bourrage puis PTS/DTS
            k = 0
            while k < len(pes) and pes[k] == 0xFF: k += 1
            if k < len(pes) and pes[k] >> 6 == 1: k += 2
            if k < len(pes) and pes[k] >> 4 == 2: k += 5
            elif k < len(pes) and pes[k] >> 4 == 3: k += 10
            else: k += 1
            pay = pes[k:]
        if code == 0xBD:
            p = pay[4:]                                        # identifiant de sous-flux (4 octets)
            if head is None:
                if p[:4] != b'SShd': continue
                hl = struct.unpack('<I', p[4:8])[0]
                typ, rate, ch, il = struct.unpack('<4I', p[8:24])
                head = dict(type=typ, rate=rate, channels=ch, interleave=il)
                p = p[8 + hl:]
                if p[:4] != b'SSbd': raise SystemExit('pas de bloc SSbd apres SShd')
                p = p[8:]
            body += p
        else:
            buf = tail + pay                                   # code d'image 00 00 01 00, a cheval sur deux paquets
            pics += buf.count(b'\x00\x00\x01\x00')
            tail = pay[-3:]
    return head, bytes(body), pics


def pcm_frames(head, body):
    """PCM 16 bits entrelace par blocs (interleave octets par voie) -> trames entrelacees normales."""
    ch, il = head['channels'], head['interleave']
    if ch == 1: return body[:len(body) & ~1]
    out = bytearray()
    chunk = il * ch
    full = len(body) // chunk
    for b in range(full):
        blk = body[b * chunk:(b + 1) * chunk]
        voices = [blk[c * il:(c + 1) * il] for c in range(ch)]
        for s in range(0, il, 2):
            for c in range(ch): out += voices[c][s:s + 2]
    return bytes(out)


TYPES = {1: 'PCM 16 bits', 0x10: 'ADPCM Sony'}


def pss_files(iso):
    from emi_iso import Img, files
    img = Img(iso)
    return img, [(name, lba, size) for name, lba, size in files(img) if name.upper().endswith('.PSS')]


def describe(name, data):
    head, body, pics = pss_parse(data)
    vid = pics / 25.0
    if not head:
        print(f'{name:22s} pas de son SShd ; image {pics} img ({vid:.1f} s a 25 i/s)'); return
    t = TYPES.get(head['type'], hex(head['type']))
    if head['type'] == 1: aud = len(body) / (head['rate'] * 2 * head['channels'])
    else: aud = len(body) / (16 * head['channels']) * 28 / head['rate']   # ADPCM : 16 octets -> 28 echantillons
    print(f"{name:22s} {t}, {head['rate']} Hz, {head['channels']} voie(s), entrelacement {head['interleave']} ; "
          f"son {aud:.1f} s, image {pics} img ({vid:.1f} s a 25 i/s)")


def main():
    if len(sys.argv) < 3: raise SystemExit(__doc__)
    cmd = sys.argv[1]
    if cmd == 'info':
        img, lst = pss_files(sys.argv[2])
        for name, lba, size in lst: describe(name, img.extent(lba, size))
    elif cmd == 'wav':
        src = sys.argv[2]
        if src.lower().endswith('.pss'):
            data = open(src, 'rb').read(); base = os.path.basename(src)[:-4]; rest = sys.argv[3:]
        else:
            want = sys.argv[3].upper()
            if not want.endswith('.PSS'): want += '.PSS'
            img, lst = pss_files(src)
            hit = [x for x in lst if x[0].upper() == want or os.path.basename(x[0]).upper() == want]
            if not hit: raise SystemExit(f'{want} introuvable')
            data = img.extent(hit[0][1], hit[0][2]); base = os.path.basename(want)[:-4]; rest = sys.argv[4:]
        out = rest[0] if rest else base.lower() + '_ps2.wav'
        head, body, pics = pss_parse(data)
        if not head: raise SystemExit('pas de son SShd dans cette video')
        if head['type'] != 1: raise SystemExit(f"son {TYPES.get(head['type'], hex(head['type']))} : non gere")
        pcm = pcm_frames(head, body)
        with wave.open(out, 'wb') as w:
            w.setnchannels(head['channels']); w.setsampwidth(2); w.setframerate(head['rate']); w.writeframes(pcm)
        print(f"ecrit : {out} ({head['rate']} Hz, {head['channels']} voie(s), {len(pcm) / (2 * head['channels'] * head['rate']):.1f} s)")
    elif cmd == 'bink':
        root = sys.argv[2]
        for dp, dn, fn in os.walk(root, followlinks=True):
            dn.sort()
            for f in sorted(fn):
                p = os.path.join(dp, f)
                with open(p, 'rb') as fh: h = fh.read(0x2000 + 64)
                subs = ''
                if h[:5] == b'SMUSH':                          # en-tete SMUSH (sous-titres, xor 0xd2) puis le Bink
                    txt = bytes(c ^ 0xd2 for c in h[5:0x2000])
                    num = txt[:16].split()[0] if txt[:16].split() else b''
                    if num.isdigit() and int(num) < 0x2000:
                        start = int(num)
                        subs = f", {txt[:start].count(b'\n') - 3} lignes de sous-titres"
                        h = h[start:start + 64]
                if h[:2] == b'\x1f\x8b':                       # membre gzip : en-tete Bink apres decompression
                    import gzip
                    with gzip.open(p, 'rb') as g: h = g.read(64)
                if h[:3] != b'BIK':
                    if f.lower().endswith(('.m4b', '.bik')):
                        print(f'{os.path.relpath(p, root):32s} pas un Bink (debut {h[:4]!r}, {os.path.getsize(p):,d} octets)')
                    continue
                frames = struct.unpack('<I', h[8:12])[0]
                w, hh, num, den = struct.unpack('<4I', h[20:36])
                na = struct.unpack('<I', h[40:44])[0]
                aud = ''
                if na:
                    rate, flags = struct.unpack('<HH', h[44 + 4 * na:48 + 4 * na])
                    aud = f", son {rate} Hz {'stereo' if flags & 0x2000 else 'mono'} {'DCT' if flags & 0x1000 else 'RDFT'}"
                fps = num / den
                print(f'{os.path.relpath(p, root):32s} {w}x{hh}, {frames} img a {fps:.2f} i/s = {frames / fps:.1f} s{aud}{subs}')
    elif cmd == 'dca':
        import subprocess, tempfile
        if len(sys.argv) < 4: raise SystemExit(__doc__)
        outdir = sys.argv[3]
        here = os.path.dirname(os.path.abspath(__file__))
        enc = os.path.join(here, 'emi_adpcm')
        src = os.path.join(here, 'emi_adpcm.c')
        if not os.path.exists(enc) or os.path.getmtime(enc) < os.path.getmtime(src):
            subprocess.check_call(['cc', '-O2', '-o', enc, src, '-lm'])
        pc = {f.lower()[:-4]: f[:-4] for f in os.listdir(outdir) if f.lower().endswith('.m4b')}
        img, lst = pss_files(sys.argv[2])
        tot = 0
        for name, lba, size in lst:
            base = os.path.basename(name)[:-4].lower()
            key = PS2_TO_PC.get(base, base)
            if key not in pc:
                print(f'{name} : pas de video PC {key}.m4b dans {outdir}, ignoree'); continue
            head, body, pics = pss_parse(img.extent(lba, size))
            if not head or head['type'] != 1:
                print(f'{name} : pas de son PCM, ignoree'); continue
            with tempfile.NamedTemporaryFile(suffix='.wav', delete=False) as t: tmp = t.name
            try:
                with wave.open(tmp, 'wb') as w:
                    w.setnchannels(head['channels']); w.setsampwidth(2); w.setframerate(head['rate'])
                    w.writeframes(pcm_frames(head, body))
                out = os.path.join(outdir, pc[key] + '.dca')
                subprocess.check_call([enc, tmp, out])
                tot += os.path.getsize(out)
            finally:
                os.unlink(tmp)
        print(f'total : {tot / 1048576:.1f} Mo')
    else: raise SystemExit(__doc__)


PS2_TO_PC = {'fini': 'finis'}  # noms PS2 -> noms des videos PC (sinon identiques, a la casse pres)


if __name__ == '__main__': main()
