#!/usr/bin/env python3
"""Fabrique le monkey4-patch.m4b du disque Dreamcast : copie de celui de ScummVM, plus nos scripts (dc/lua/*.lua)
ajoutes comme membres a part ; residualvm-prefs.lua (source Lua lancee par _options.lua) se termine par un
dofile de chacun (une erreur dans nos scripts n'empeche donc pas le reste de residualvm-prefs.lua de marcher).

  python3 tools/emi_dc_patch.py <monkey4-patch.m4b d'origine> <sortie.m4b> script.lua [autre.lua ...]
"""
import struct, sys, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from emi_m4b import entries, read_member

def write_labn(path, members):
    """Archive LABN « Monkey4 » (lue par engines/grim/lab.cpp) : en-tete, table, noms XOR 0x96, donnees."""
    names = b''; offs = []
    for name, _ in members:
        offs.append(len(names)); names += name.replace('/', '\\').encode('latin-1') + b'\0'
    enc = bytes(c ^ 0x96 if c else 0 for c in names)
    table_off = 20 + 16 * len(members)
    pos = table_off + len(enc); recs = b''; data = b''
    for (name, b), no in zip(members, offs):
        recs += struct.pack('<IIII', no, pos + len(data), len(b), 0); data += b
    hdr = b'LABN' + struct.pack('<IIII', 0x10000, len(members), len(enc), table_off + 0x13d0f)
    open(path, 'wb').write(hdr + recs + enc + data)

def main():
    if len(sys.argv) < 4: raise SystemExit(__doc__)
    src, dst, scripts = sys.argv[1], sys.argv[2], sys.argv[3:]
    with open(src, 'rb') as f:
        members = [(n, read_member(f, o, s)) for n, o, s in entries(src)]
    # "fichier=nom/dans/l/archive" : membre range sous ce nom (ex. donnees PS2 : x.cosb=fx/savescreen.cosb), qui
    # remplace le membre de meme nom des archives du jeu (monkey4-patch.m4b passe en premier)
    names = [p.split('=', 1)[1].lower() if '=' in p else os.path.basename(p).lower() for p in scripts]
    scripts = [p.split('=', 1)[0] for p in scripts]
    # fichiers non Lua (polices PS2...) : ajoutes tels quels, sans dofile
    extra = b''.join(b'\ndofile("' + n.encode() + b'")' for n in names if n.endswith('.lua') and '/' not in n) + b'\n'
    found = False
    for i, (n, b) in enumerate(members):
        if n.lower() == 'residualvm-prefs.lua':
            members[i] = (n, b.rstrip(b'\0') + b'\n' + extra); found = True
    if not found: raise SystemExit('residualvm-prefs.lua absent de ' + src)
    members = [m for m in members if m[0].lower() not in names] + [(n, open(p, 'rb').read()) for n, p in zip(names, scripts)]
    if os.path.exists(dst): os.remove(dst)   # casse un eventuel lien dur vers l'original
    write_labn(dst, members)
    pvq = [n for n in names if n.endswith('.pvq')]
    tvq = [n for n in names if n.endswith('.tvq')]
    shown = [n for n in names if not n.endswith(('.pvq', '.tvq'))] + ([f'{len(pvq)} textures VQ (.pvq)'] if pvq else []) \
        + ([f'{len(tvq)} decors VQ (.tvq)'] if tvq else [])
    print(f'{dst} : {len(members)} fichiers, ajouts Dreamcast : {", ".join(shown)}')

if __name__ == '__main__': main()
