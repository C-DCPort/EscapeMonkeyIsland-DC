#!/usr/bin/env python3
"""Allege les maillages EMI (.meshb, format PC) : moins de triangles et de sommets, donc moins de RAM sur la Dreamcast
(chaque acteur garde sa propre copie des sommets : 16 singes au village de l'ile aux singes).

Methode : effondrement d'aretes vers un sommet existant (le sommet retire prend la place d'un voisin garde ; aucun
sommet n'est cree ni deplace), ordre par erreur quadrique (Garland-Heckbert) ; chaque sommet garde ses attributs
(position, normale, couleur, coordonnees de texture, influences des os), donc l'habillage reste valable.
Garde-fous :
  - sommets du bord et des coutures (meme position que d'autres sommets : coutures de texture) jamais retires ;
  - effondrement seulement entre sommets de meme articulation principale (sinon les plis des membres se deforment) ;
  - condition de lien (pas de pli de la surface), pas de triangle retourne ni ecrase, chaque face garde un triangle ;
  - cout ajoute pour l'ecart des coordonnees de texture et des couleurs.

  python3 tools/emi_meshdecim.py entree.meshb sortie.meshb [ratio]   (ratio = part des triangles gardee, 0.5)
  emi_dcraw.py l'applique aux maillages de tools/emi_meshdecim.lst.
"""
import fnmatch, heapq, math, os, struct, sys


class _R:
    def __init__(self, d): self.d, self.p = d, 0
    def take(self, n):
        if self.p + n > len(self.d): raise ValueError('tronque')
        b = self.d[self.p:self.p + n]; self.p += n; return b
    def u32(self): return struct.unpack('<I', self.take(4))[0]
    def f32(self): return struct.unpack('<f', self.take(4))[0]


def parse(d):
    r = _R(d)
    n = r.u32(); r.take(n)
    r.take(4 + 12 + 12 + 12 + 8)
    for _ in range(r.u32()):
        n = r.u32(); r.take(n + 4)
    head = d[:r.p]
    typ = r.u32()
    if typ not in (3, 18, 19): raise ValueError('type %d' % typ)
    nv = r.u32()
    pos = [struct.unpack_from('<3f', d, r.p + 12 * i) for i in range(nv)]; r.take(12 * nv)
    nrm = None
    if typ != 18:
        nrm = [d[r.p + 12 * i:r.p + 12 * i + 12] for i in range(nv)]; r.take(12 * nv)
    col = [d[r.p + 4 * i:r.p + 4 * i + 4] for i in range(nv)]; r.take(4 * nv)
    uv = None
    if typ != 3:
        uv = [struct.unpack_from('<2f', d, r.p + 8 * i) for i in range(nv)]; r.take(8 * nv)
    faces = []
    for _ in range(r.u32()):
        fl = r.u32(); ht = r.u32(); tex = r.u32() if ht else None
        ni = r.u32()
        if ni % 3: raise ValueError('index')
        idx = struct.unpack_from('<%dH' % ni, d, r.p); r.take(2 * ni)
        faces.append([fl, ht, tex, [tuple(idx[i:i + 3]) for i in range(0, ni, 3)]])
    bones = None
    if r.p < len(d):
        hb = r.u32()
        if hb == 1:
            nb = r.u32()
            st = r.p
            for _ in range(nb):
                n = r.u32(); r.take(n)
            names = d[st:r.p]
            ni = r.u32()
            infos = [struct.unpack_from('<IIf', d, r.p + 12 * i) for i in range(ni)]; r.take(12 * ni)
            bones = (nb, names, infos)
        else:
            bones = (hb,)
    tail = d[r.p:]
    return dict(head=head, typ=typ, pos=pos, nrm=nrm, col=col, uv=uv, faces=faces, bones=bones, tail=tail)


def build(m, keep):
    """Octets du maillage avec les seuls sommets de keep (dans l'ordre), faces deja renumerotees."""
    o = bytearray(m['head'])
    o += struct.pack('<II', m['typ'], len(keep))
    for v in keep: o += struct.pack('<3f', *m['pos'][v])
    if m['nrm'] is not None:
        for v in keep: o += m['nrm'][v]
    for v in keep: o += m['col'][v]
    if m['uv'] is not None:
        for v in keep: o += struct.pack('<2f', *m['uv'][v])
    o += struct.pack('<I', len(m['faces']))
    for fl, ht, tex, tris in m['faces']:
        o += struct.pack('<II', fl, ht)
        if ht: o += struct.pack('<I', tex)
        o += struct.pack('<I', 3 * len(tris))
        for t in tris: o += struct.pack('<3H', *t)
    b = m['bones']
    if b is not None:
        if len(b) == 1:
            o += struct.pack('<I', b[0])
        else:
            nb, names, groups = b
            o += struct.pack('<II', 1, nb) + names
            infos = [x for v in keep for x in groups[v]]
            o += struct.pack('<I', len(infos))
            for inc, j, w in infos: o += struct.pack('<IIf', inc, j, w)
    o += m['tail']
    return bytes(o)


def _sub(a, b): return (a[0] - b[0], a[1] - b[1], a[2] - b[2])
def _cross(a, b): return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])
def _dot(a, b): return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def decimate(d, ratio=0.5):
    """(octets, triangles avant, apres, sommets avant, apres) ; d tel quel si le maillage ne s'y prete pas."""
    try:
        m = parse(d)
    except (ValueError, struct.error):
        return d, 0, 0, 0, 0
    pos, nv = m['pos'], len(m['pos'])
    T = []  # [a, b, c, face]
    for fi, f in enumerate(m['faces']):
        for t in f[3]:
            if max(t) >= nv: return d, 0, 0, 0, 0
            T.append([t[0], t[1], t[2], fi])
    nt0 = len(T)
    if nt0 < 40: return d, nt0, nt0, nv, nv
    # influences par sommet (une suite commence a inc == 1) ; articulation principale
    joint = [0] * nv
    b = m['bones']
    if b is not None and len(b) == 3:
        nb, names, infos = b
        groups = []
        for inc, j, w in infos:
            if inc == 1 or not groups: groups.append([])
            groups[-1].append((inc, j, w))
        if len(groups) != nv or infos[0][0] != 1: return d, nt0, nt0, nv, nv
        for v, g in enumerate(groups): joint[v] = max(g, key=lambda x: x[2])[1]
        m['bones'] = (nb, names, groups)
    # sommets verrouilles : bord (arete d'un seul triangle) et coutures (position partagee)
    locked = [False] * nv
    seen = {}
    for v, p in enumerate(pos):
        k = (round(p[0], 5), round(p[1], 5), round(p[2], 5))
        if k in seen: locked[v] = locked[seen[k]] = True
        else: seen[k] = v
    ecount = {}
    for a, bb, c, _ in T:
        for x, y in ((a, bb), (bb, c), (c, a)):
            e = (x, y) if x < y else (y, x)
            ecount[e] = ecount.get(e, 0) + 1
    for (x, y), n in ecount.items():
        if n != 2: locked[x] = locked[y] = True
    # quadriques (plans des triangles, ponderes par l'aire)
    Q = [[0.0] * 10 for _ in range(nv)]
    vt = [set() for _ in range(nv)]
    for ti, (a, bb, c, _) in enumerate(T):
        vt[a].add(ti); vt[bb].add(ti); vt[c].add(ti)
        n = _cross(_sub(pos[bb], pos[a]), _sub(pos[c], pos[a]))
        ln = math.sqrt(_dot(n, n))
        if ln < 1e-12: continue
        nx, ny, nz = n[0] / ln, n[1] / ln, n[2] / ln
        dd = -(nx * pos[a][0] + ny * pos[a][1] + nz * pos[a][2])
        w = ln * 0.5
        q = (nx * nx, nx * ny, nx * nz, nx * dd, ny * ny, ny * nz, ny * dd, nz * nz, nz * dd, dd * dd)
        for v in (a, bb, c):
            Qv = Q[v]
            for i in range(10): Qv[i] += w * q[i]
    lo = [min(p[i] for p in pos) for i in range(3)]
    hi = [max(p[i] for p in pos) for i in range(3)]
    diag2 = sum((hi[i] - lo[i]) ** 2 for i in range(3)) or 1.0
    uv = m['uv']
    col = m['col']

    def qerr(q, p):
        x, y, z = p
        return (q[0] * x * x + 2 * q[1] * x * y + 2 * q[2] * x * z + 2 * q[3] * x + q[4] * y * y + 2 * q[5] * y * z
                + 2 * q[6] * y + q[7] * z * z + 2 * q[8] * z + q[9])

    def nbr(v):
        s = set()
        for ti in vt[v]:
            t = T[ti]
            s.add(t[0]); s.add(t[1]); s.add(t[2])
        s.discard(v)
        return s

    def cost(u, v):
        q = [Q[u][i] + Q[v][i] for i in range(10)]
        c = max(qerr(q, pos[v]), 0.0)
        e = _sub(pos[u], pos[v])
        c += 1e-4 * _dot(e, e)  # departage : aretes courtes d'abord
        if uv is not None:
            du = (uv[u][0] - uv[v][0]) ** 2 + (uv[u][1] - uv[v][1]) ** 2
            c += du * diag2 * 0.05
        if col[u] != col[v]:
            dc = sum((col[u][i] - col[v][i]) ** 2 for i in range(4)) / (4 * 255.0 * 255.0)
            c += dc * diag2 * 0.02
        return c

    ver = [0] * nv
    heap = []

    def push(u):
        if locked[u] or dead[u]: return
        best = None
        for v in nbr(u):
            if joint[v] != joint[u]: continue
            c = cost(u, v)
            if best is None or c < best[0]: best = (c, v)
        if best: heapq.heappush(heap, (best[0], u, best[1], ver[u]))

    dead = [False] * nv
    alive = nt0
    fcount = [len(f[3]) for f in m['faces']]
    for u in range(nv): push(u)
    target = max(int(nt0 * ratio), 20)

    def ok(u, v):
        nu, nvs = nbr(u), nbr(v)
        if v not in nu: return False
        if len(nu & nvs) > 2: return False  # condition de lien
        lost = {}
        for ti in vt[u]:
            t = T[ti]
            if v in t[:3]:
                lost[t[3]] = lost.get(t[3], 0) + 1
                continue
            p = [pos[x] for x in t[:3]]
            n0 = _cross(_sub(p[1], p[0]), _sub(p[2], p[0]))
            p = [pos[v] if x == u else pos[x] for x in t[:3]]
            n1 = _cross(_sub(p[1], p[0]), _sub(p[2], p[0]))
            l0, l1 = math.sqrt(_dot(n0, n0)), math.sqrt(_dot(n1, n1))
            if l1 < 1e-9 * diag2: return False
            if l0 > 0 and _dot(n0, n1) < 0.3 * l0 * l1: return False
        for fi, k in lost.items():
            if fcount[fi] - k < 1: return False
        return True

    while heap and alive > target:
        c, u, v, vr = heapq.heappop(heap)
        if dead[u] or dead[v] or vr != ver[u]: continue
        if not ok(u, v):
            ver[u] += 1
            continue
        touched = nbr(u) | {v}
        for ti in list(vt[u]):
            t = T[ti]
            if v in t[:3]:
                for x in t[:3]:
                    if x != u: vt[x].discard(ti)
                fcount[t[3]] -= 1
                alive -= 1
                t[0] = -1
            else:
                for i in range(3):
                    if t[i] == u: t[i] = v
                vt[v].add(ti)
        vt[u] = set()
        dead[u] = True
        for i in range(10): Q[v][i] += Q[u][i]
        for x in touched:
            ver[x] += 1
            push(x)
    # renumerotation
    used = sorted({x for t in T if t[0] >= 0 for x in t[:3]})
    if len(used) >= nv - 2: return d, nt0, nt0, nv, nv
    new = {v: i for i, v in enumerate(used)}
    for f in m['faces']: f[3] = []
    for t in T:
        if t[0] >= 0: m['faces'][t[3]][3].append((new[t[0]], new[t[1]], new[t[2]]))
    out = build(m, used)
    return out, nt0, alive, nv, len(used)


def load_list(path):
    """[(motif, ratio)] de tools/emi_meshdecim.lst (lignes 'motif ratio', # commentaire)."""
    out = []
    if not os.path.isfile(path): return out
    for line in open(path):
        line = line.split('#')[0].split()
        if len(line) >= 2: out.append((line[0].lower(), float(line[1])))
    return out


def ratio_for(name, rules):
    n = name.lower().replace('\\', '/')
    for pat, r in rules:
        if fnmatch.fnmatch(n, pat) or fnmatch.fnmatch(os.path.basename(n), pat): return r
    return None


if __name__ == '__main__':
    if len(sys.argv) < 3: raise SystemExit(__doc__)
    d = open(sys.argv[1], 'rb').read()
    o, a, b, va, vb = decimate(d, float(sys.argv[3]) if len(sys.argv) > 3 else 0.5)
    open(sys.argv[2], 'wb').write(o)
    print('%s : triangles %d -> %d, sommets %d -> %d, %d -> %d octets' % (sys.argv[2], a, b, va, vb, len(d), len(o)))
