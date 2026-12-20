#!/usr/bin/env python3
"""Reordonne les triangles des faces des maillages EMI (.meshb, format PC) pour former de longues bandes.

Le rendu Dreamcast (gfx_pvr.cpp, PvrMath::StripBuilder) envoie un triangle de plus par sommet tant que le triangle
suivant de la face partage l'arete (avant-dernier, dernier sommet) ; sinon il repart avec 3 sommets. Dans l'ordre
d'origine des fichiers, les triangles voisins se suivent mal (2,1 sommets par triangle visible au bar) : ici on
les remet dans l'ordre d'un parcours en bandes (methode gloutonne : depart par le triangle ayant le moins de
voisins libres, puis on suit l'arete de sortie ; 3 sens de depart essayes, le plus long garde).

Seul l'ordre des triangles change : memes triangles, memes sommets dans le meme ordre (sens de la face garde pour le
culling), meme taille de fichier. Les faces transparentes (drapeaux kAlphaBlend / kUnknownBlend) gardent leur ordre
(dessin sans tri ni profondeur ecrite : l'ordre peut s'y voir). Les modeles 3D opaques ecrivent la profondeur : leur
ordre de dessin ne change rien a l'image.

Mesure sur les 476 maillages du PC (vues de face, de cote, en biais) : 2,12 -> 1,85 sommets par triangle visible
(-13 % de sommets transformes en sommets PVR et envoyes), 2,06 -> 1,46 sans culling.

  python3 tools/emi_meshstrip.py entree.meshb sortie.meshb    (pour essai ; emi_dcraw.py l'applique a dcraw.m4b)
"""
import collections, heapq, struct, sys

BLEND = 0x10000 | 0x40000


def _faces(d):
    """[(decalage des index, nombre de triangles, drapeaux)] des faces d'un .meshb PC, ou None si format inattendu."""
    p = 0
    def u32():
        nonlocal p
        v = struct.unpack_from('<I', d, p)[0]
        p += 4
        return v
    n = u32(); p += n                 # nom
    p += 4 + 12 + 12 + 12 + 8         # rayon, centre, deux boites, numTexSets, setType
    for _ in range(u32()):            # textures : nom + drapeaux
        n = u32(); p += n + 4
    typ = u32()
    if typ not in (3, 18, 19):
        return None
    nv = u32()
    p += 12 * nv                      # positions
    if typ != 18: p += 12 * nv        # normales
    p += 4 * nv                       # couleurs
    if typ != 3: p += 8 * nv          # coordonnees de texture
    out = []
    for _ in range(u32()):
        fl = u32()
        if u32(): p += 4              # texture
        nt = u32() // 3
        out.append((p, nt, fl, nv))
        p += 6 * nt
        if p > len(d):
            return None
    return out


def stripify(T):
    """Ordre des triangles (liste de triplets) pour des bandes longues : liste d'indices dans T."""
    n = len(T)
    if n < 3:
        return list(range(n))
    E = collections.defaultdict(list)
    for i, (a, b, c) in enumerate(T):
        for x, y in ((a, b), (b, c), (c, a)):
            E[(x, y) if x < y else (y, x)].append(i)
    used = [False] * n

    def deg(i):
        a, b, c = T[i]
        k = 0
        for x, y in ((a, b), (b, c), (c, a)):
            for j in E[(x, y) if x < y else (y, x)]:
                if j != i and not used[j]:
                    k += 1
                    break
        return k

    def walk(i, a, b):
        out, vis = [i], {i}
        while True:
            j = -1
            for jj in E[(a, b) if a < b else (b, a)]:
                if jj not in vis and not used[jj]:
                    j = jj
                    break
            if j < 0:
                return out
            t = T[j]
            x = t[0] ^ t[1] ^ t[2] ^ a ^ b
            if x == a or x == b or a not in t or b not in t:
                return out
            out.append(j); vis.add(j)
            a, b = b, x

    heap = [(deg(i), i) for i in range(n)]
    heapq.heapify(heap)
    order = []
    while heap:
        d0, s = heapq.heappop(heap)
        if used[s]:
            continue
        d1 = deg(s)
        if d1 != d0:  # degre perime (voisins pris depuis) : remis a sa vraie place
            heapq.heappush(heap, (d1, s))
            continue
        a, b, c = T[s]
        best = None
        for x, y in ((b, c), (c, a), (a, b)):
            w = walk(s, x, y)
            if best is None or len(w) > len(best):
                best = w
        for j in best:
            used[j] = True
        order += best
    return order


def reorder(d):
    """Octets du .meshb avec les triangles de chaque face opaque reordonnes ; d tel quel si format inattendu."""
    try:
        faces = _faces(d)
    except struct.error:
        return d, 0
    if not faces:
        return d, 0
    out = bytearray(d)
    nf = 0
    for off, nt, fl, nv in faces:
        if fl & BLEND or nt < 3:
            continue
        T = [struct.unpack_from('<3H', d, off + 6 * i) for i in range(nt)]
        if any(max(t) >= nv for t in T):
            continue
        o = stripify(T)
        if sorted(o) != list(range(nt)):
            continue  # garde-fou : chaque triangle exactement une fois
        for k, i in enumerate(o):
            struct.pack_into('<3H', out, off + 6 * k, *T[i])
        nf += 1
    return bytes(out), nf


if __name__ == '__main__':
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    src = open(sys.argv[1], 'rb').read()
    dst, nf = reorder(src)
    open(sys.argv[2], 'wb').write(dst)
    print(f'{nf} face(s) reordonnee(s)')
