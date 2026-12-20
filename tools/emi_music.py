#!/usr/bin/env python3
"""Musique haute qualite pour la Dreamcast : Textures/spago (MP3 44,1 kHz stereo) -> Textures/dcmus (ADPCM IMA
22 050 Hz stereo, tools/emi_music.c), a cote, dans les memes sous-dossiers ; les reperes .jmm sont recopies.

  python3 tools/emi_music.py <dossier des donnees PC, celui qui contient Textures>

Le jeu Dreamcast joue Textures/dcmus s'il existe (patch scummvm-emi-musicdc), sinon Textures/spago.
Deja converti et plus recent que la source : saute (relancer est rapide).
"""
import os, shutil, subprocess, sys


def main():
    if len(sys.argv) != 2: raise SystemExit(__doc__)
    root = sys.argv[1]
    tex = None
    for dp, dn, fn in os.walk(root, followlinks=True):
        for d in dn:
            if d.lower() == 'spago' and os.path.basename(dp).lower() == 'textures':
                tex = dp
        if tex: break
    if not tex: raise SystemExit(f'Textures/spago introuvable sous {root}')
    src = os.path.join(tex, [d for d in os.listdir(tex) if d.lower() == 'spago'][0])
    dst = os.path.join(tex, 'dcmus')
    here = os.path.dirname(os.path.abspath(__file__))
    enc = os.path.join(here, 'emi_music')
    c = os.path.join(here, 'emi_music.c')
    if not os.path.exists(enc) or os.path.getmtime(enc) < os.path.getmtime(c):
        subprocess.check_call(['cc', '-O2', '-o', enc, c, '-lm'])
    n = skipped = 0; tin = tout = 0
    for dp, dn, fn in os.walk(src, followlinks=True):
        rel = os.path.relpath(dp, src)
        od = os.path.join(dst, rel)
        os.makedirs(od, exist_ok=True)
        for f in sorted(fn):
            s = os.path.join(dp, f); o = os.path.join(od, f)
            if os.path.exists(o) and os.path.getmtime(o) >= os.path.getmtime(s):
                skipped += 1; tin += os.path.getsize(s); tout += os.path.getsize(o); continue
            with open(s, 'rb') as fh: head = fh.read(4)
            if f.lower().endswith('.m4b') and head == b'RIFF':
                subprocess.check_call([enc, s, o])
                n += 1
            else:
                shutil.copy2(s, o)   # .jmm (reperes de boucle) et autres
            tin += os.path.getsize(s); tout += os.path.getsize(o)
    print(f'{n} morceaux convertis, {skipped} deja faits ; {tin / 1048576:.0f} Mo (spago) -> {tout / 1048576:.0f} Mo (dcmus) dans {dst}')


if __name__ == '__main__': main()
