#!/usr/bin/env python3
"""Rejeu d'une trace du tas de la DC (build EMI_HEAPTRACE=1, fichier /sd/emi_heap_NNN.bin, dc/emi/dc_heaptrace.inc).

Reconstruit la carte exacte du tas a chaque instant a partir de la photo du debut de la trace et de chaque
malloc / free notes sur la console, puis la compare aux photos suivantes (controle). Rapport :
  - courbe : RAM prise, libre, plus grand trou, nombre de trous, ligne du journal correspondante ;
  - demandes refusees : etat du tas a cet instant, trous assez grands ou non ;
  - qui morcelle : petits blocs pris coinces entre deux trous (par appelant), blocs nes pendant la trace et toujours
    vivants a la fin (par appelant, avec l'etendue d'adresses) ;
  - son : chaque tour en retard du fil son, avec l'activite de l'allocateur juste avant ;
  - carte du tas en caracteres (au pire moment).

Usage : tools/heaptrace.py emi_heap_NNN.bin [--log emi_log_NNN.txt]   (ou le journal du port serie seul, lignes HT)
        [--elf dc/emi/emi.elf] [--csv courbe.csv]
        [--at MS] [--top N]
--elf : noms des appelants (sh-elf-addr2line, source /opt/toolchains/dc/kos/environ.sh avant).
"""
import argparse, bisect, os, re, shutil, struct, subprocess, sys
from collections import defaultdict

ALLOC, FREE, FAIL, MARK, TIME, STALL, SOUND, SNAP, LABEL, LEND, START, LOST = range(12)
KB = 1024
FAKE = {0: "(inconnu)", 1: "(reserve de secours)", 2: "(reserve de la sauvegarde)", 3: "(essai emiRamRoom)", 4: "(zone Lua)"}
FASTMAX = 80  # dlmalloc 2.7 : blocs de "fastbins" (rendus mais encore marques pris dans une photo)


def from_text(raw):
    """journal du port serie (sans carte SD) : derniere trace "HT <base64>" et le journal qui la precede"""
    import base64
    t = raw.replace(b"\r", b"")
    end = t.rfind(b"===== FIN DE LA TRACE")
    start = t.rfind(b"===== TRACE DU TAS", 0, end if end >= 0 else len(t))
    if start < 0:
        sys.exit("aucune trace du tas (lignes HT) dans ce journal : build EMI_HEAPTRACE=1 ?")
    body = t[start:end if end >= 0 else len(t)]
    data = base64.b64decode(b"".join(l[3:] for l in body.split(b"\n") if l.startswith(b"HT ")))
    jstart = t.rfind(b"===== JOURNAL EMI-DC", 0, start)
    return data, (t[jstart:start] if jstart >= 0 else None)


def load_v2(raw):
    """format 2 (port serie) : lignes "HT E|C|S|H<base64 48 octets>" ; renvoie dict ou None"""
    import base64
    t = raw.replace(b"\r", b"")
    end = t.rfind(b"===== FIN DE LA TRACE")
    start = t.rfind(b"===== TRACE DU TAS (format 2", 0, end if end >= 0 else len(t))
    if start < 0 and not re.search(rb"(?m)^HT [ECSH]", t):
        return None
    lines = t[start if start >= 0 else 0:end if end >= 0 else len(t)].split(b"\n")
    sec = defaultdict(list)
    for l in lines:
        if l.startswith(b"HT ") and len(l) >= 68 and l[3:4] in b"ECSH":
            try:
                sec[l[3:4].decode()].extend(struct.unpack("<12I", base64.b64decode(l[4:68])))
            except Exception:
                pass
    if not sec.get("H"):
        return None
    h = sec["H"]
    if h[0] != 0x32484D45:
        sys.exit("en-tete de trace (format 2) illisible")
    hdr = dict(base=h[2], end=h[3], top=h[4], snapwords=h[5], flags=h[6], sent=h[7], total=h[8], lost=h[9], ms=h[10], reserve=h[11])
    c = sec["C"]
    callers = {}
    for i in range(0, len(c) - 1, 2):
        if c[i]:
            callers[c[i]] = c[i + 1]
    ev = sec["E"]
    pad = (-2 * hdr["sent"]) % 12
    if pad:
        ev = ev[:-pad]
    ev = ev[-2 * hdr["sent"]:] if hdr["sent"] else []
    jstart = t.rfind(b"===== JOURNAL EMI-DC", 0, start if start >= 0 else len(t))
    return dict(hdr=hdr, callers=callers, events=ev, snap=sec["S"][:hdr["snapwords"]], expected_ev=hdr["sent"],
                logtext=t[jstart:start] if jstart >= 0 else None)


def report_v2(tr, a):
    hdr, cmap = tr["hdr"], tr["callers"]
    names = Names(a.elf, list(cmap.values()))
    cname = lambda i: cmap.get(i, 0)
    log = Log(a.log) if a.log else (Log(raw=tr["logtext"]) if tr["logtext"] else None)

    def where(pos):
        if not log:
            return ""
        no, txt = log.line(pos)
        return "  [journal l.%s] %s" % (no, txt[:110]) if no else "  " + txt

    ev = tr["events"]
    nrec = len(ev) // 2
    print("Trace format 2 : tas %08x-%08x (sommet %08x), %d evenements recus sur %d envoyes (%d enregistres depuis la "
          "moitie la plus ancienne), %d perdus, photo %d mots%s" % (hdr["base"], hdr["end"], hdr["top"], nrec, hdr["sent"],
          hdr["total"], hdr["lost"], hdr["snapwords"], " (INCOMPLETE)" if hdr["flags"] else ""))
    # photo -> carte
    heap = Heap(hdr["base"], hdr["end"])
    heap.cname = cname
    live, chunks, top = heap.from_snap(hdr["base"], tr["snap"])
    heap.live, heap.top = live, top
    # evenements : appelant / naissance des blocs vivants, refus, son
    last = {}
    ms, mark = 0, 0
    fails, sounds, stalls, lends = [], [], [], 0
    bycall = defaultdict(lambda: [0, 0])
    for k in range(0, len(ev) - 1, 2):
        w0, w1 = ev[k], ev[k + 1]
        op = w0 >> 28
        if op == TIME:
            ms = w0 & 0x0FFFFFFF
        elif op == MARK:
            mark = w1
        elif op == ALLOC:
            c = 0x8C000000 + ((w0 & 0x1FFFFF) << 3) - 8
            sz = (w1 >> 12) << 3
            cl = cname(w1 & 0xFFF)
            last[c] = (sz, cl, ms, mark)
            bycall[cl][0] += 1; bycall[cl][1] += sz
        elif op == FAIL:
            fails.append((ms, mark, w1, cname(w0 & 0xFFF)))
        elif op == SOUND:
            sounds.append((w1, (w0 & 0x0FFFFFFF), mark))
        elif op == STALL:
            stalls.append((ms, w0 & 0x0FFFFFFF, w1 >> 8, w1 & 0xFF))
        elif op == LEND:
            lends += 1
    known = 0
    for c, b in heap.live.items():
        x = last.get(c)
        if x and x[0] == b[0]:
            if b[1] in (-1, None) or b[1] == x[1]:
                b[1] = x[1]
            b[2], b[3] = x[2], True
            known += 1
    st = heap.stats()
    print("Carte a %d ms : pris %d Ko en %d blocs (appelant connu pour %d), libre %d Ko dans le tas + %d Ko au-dessus, "
          "plus grand trou %d Ko, %d trous" % (hdr["ms"], st["used"] // KB, st["nblocks"], known,
          (st["free"] - (hdr["end"] - top)) // KB, (hdr["end"] - top) // KB, st["big"] // KB, st["holes"]))
    hs = sorted((s for _, s in heap.holes()), reverse=True)
    print("Plus grands trous (Ko) : %s" % " ".join(str(s // KB) for s in hs[:16]))
    print("Octets libres par taille de trou : " + ", ".join("%s: %d Ko (%d)" % (lab, sum(s for s in hs if lo <= s < hi) // KB,
          sum(1 for s in hs if lo <= s < hi)) for lab, lo, hi in (("<256", 0, 256), ("256-1K", 256, KB), ("1-4K", KB, 4 * KB),
          ("4-16K", 4 * KB, 16 * KB), ("16-64K", 16 * KB, 64 * KB), (">=64K", 64 * KB, 1 << 30))))
    print("Blocs pris par taille : " + ", ".join("%s: %d (%d Ko)" % (lab, sum(1 for b in heap.live.values() if lo <= b[0] < hi),
          sum(b[0] for b in heap.live.values() if lo <= b[0] < hi) // KB) for lab, lo, hi in (("<=64", 0, 65), ("<=256", 65, 257),
          ("<=1K", 257, KB + 1), ("<=4K", KB + 1, 4 * KB + 1), (">4K", 4 * KB + 1, 1 << 30))))
    print("\n== Par Mo de RAM ==")
    for mb in range(hdr["base"] >> 20 << 20, top, 1 << 20):
        e = mb + (1 << 20)
        uu = sum(min(k + b[0], e) - max(k, mb) for k, b in heap.live.items() if k < e and k + b[0] > mb)
        nsmall = sum(1 for k, b in heap.live.items() if mb <= k < e and b[0] <= 256)
        nh = sum(1 for k, s in heap.holes() if mb <= k < e)
        print("  %08x : pris %4d Ko, %5d petits blocs, %4d trous" % (mb, uu // KB, nsmall, nh))
    tot, rows = pinners(heap, names, a.top, minmerge=4 * KB)
    print("\n== Petits groupes de blocs coinces entre deux trous (deplaces : %d Ko d'un seul tenant en plus) ==" % (tot // KB))
    for nm, nb, by, mg in rows:
        print("  %6d blocs %7d Ko  trous %7d Ko  %s" % (nb, by // KB, mg // KB, nm))
    print("\n== Blocs vivants par appelant (appelant connu) ==")
    agg = defaultdict(lambda: [0, 0])
    for b in heap.live.values():
        agg[b[1]][0] += 1; agg[b[1]][1] += b[0]
    for cl, (nb, by) in sorted(agg.items(), key=lambda kv: -kv[1][1])[:a.top]:
        print("  %6d blocs %7d Ko  %s" % (nb, by // KB, names(cl) if cl not in (-1, None) else "(petit bloc, naissance avant la trace recue)"))
    print("\n== Allocations dans la trace recue (par appelant) ==")
    for cl, (nb, by) in sorted(bycall.items(), key=lambda kv: -kv[1][0])[:a.top]:
        print("  %7d allocations %7d Ko  %s" % (nb, by // KB, names(cl)))
    print("\n== Demandes refusees : %d (blocs pris dans la reserve de la sauvegarde : %d) ==" % (len(fails), lends))
    seen = set()
    for t, pos, size, cl in fails:
        key = (cl, size // 1024)
        if key in seen and len(seen) > 30:
            continue
        seen.add(key)
        print("  %8d ms : %7d octets  %s%s" % (t, size, names(cl), where(pos)))
    print("\n== Son : %d tours en retard ==" % len(sounds))
    for t, gap, pos in sounds[:30]:
        print("  %8d ms : %d ms%s" % (t, gap // 1000, where(pos)))
    if stalls:
        print("Operations les plus longues : " + ", ".join("%.1f ms (%s, %d ms)" % (s[1] / 1000, ("malloc", "free", "realloc")[min(s[3], 2)], s[0]) for s in sorted(stalls, key=lambda s: -s[1])[:10]))
    print("\n== Carte du tas (une ligne = 256 Ko, un caractere = 2 Ko) ==")
    for ln in ascii_map(heap):
        print(ln)


def load(path):
    d = open(path, "rb").read()
    logtext = None
    if d[:4] != b"EMHT":
        d, logtext = from_text(d)
    w = struct.unpack_from("<10I", d, 0)
    if w[0] != 0x54484D45:
        sys.exit("%s : pas une trace EMHT" % path)
    hdr = dict(version=w[1], base=w[2], end=w[3], segwords=w[4], ncallers=w[5], lognum=w[6], lost=w[7], snaps=w[8], snapmaxus=w[9])
    o = 40
    callers = list(struct.unpack_from("<%dI" % hdr["ncallers"], d, o)); o += 4 * hdr["ncallers"]
    (nseg,) = struct.unpack_from("<I", d, o); o += 4
    segs = []
    for _ in range(nseg):
        seq, n = struct.unpack_from("<2I", d, o); o += 8
        n = min(n, (len(d) - o) // 4)
        segs.append((seq, struct.unpack_from("<%dI" % n, d, o))); o += 4 * n
    return hdr, callers, segs, logtext


class Log:
    """Positions du journal (repere MARK = octets ecrits depuis le demarrage) -> lignes du fichier emi_log_NNN.txt"""
    def __init__(self, path=None, raw=None):
        if raw is None:
            raw = open(path, "rb").read()
        raw = raw.replace(b"\r", b"")
        first = raw.find(b"\n") + 1
        m = re.search(rb"\((\d+) plus anciens ecrases\)", raw[:first])
        self.dropped = int(m.group(1)) if m else 0
        body = raw[first:]
        endm = body.rfind(b"===== FIN DU JOURNAL")
        if endm >= 0:
            body = body[:endm]
        self.starts, self.lines = [], []
        pos = 0
        for ln in body.split(b"\n"):
            self.starts.append(self.dropped + pos)
            self.lines.append(ln.decode("latin-1").rstrip("\r"))
            pos += len(ln) + 1

    def line(self, logpos):
        """derniere ligne complete avant la position logpos"""
        i = bisect.bisect_right(self.starts, logpos - 1) - 1
        if i < 0:
            return None, "(avant le debut du journal garde)"
        if logpos - 1 < self.starts[i] + len(self.lines[i]) and i > 0:
            i -= 1
        return i + 1, self.lines[i]


class Names:
    def __init__(self, elf, callers):
        self.n = dict(FAKE)
        if elf and shutil.which("sh-elf-addr2line") and os.path.isfile(elf):
            addrs = sorted({c for c in callers if c > 0x8c000000})
            for i in range(0, len(addrs), 400):
                part = addrs[i:i + 400]
                out = subprocess.run(["sh-elf-addr2line", "-f", "-C", "-e", elf] + ["0x%x" % (a - 2) for a in part],
                                     capture_output=True, text=True).stdout.split("\n")
                for k, a in enumerate(part):
                    fn = out[2 * k] if 2 * k < len(out) else "?"
                    loc = out[2 * k + 1] if 2 * k + 1 < len(out) else ""
                    self.n[a] = "%s (%s)" % (fn[:90], os.path.basename(loc))
        elif elf:
            print("(--elf : sh-elf-addr2line introuvable ou ELF absent : appelants en adresses)")

    def __call__(self, c):
        return self.n.get(c, "%08x" % c)


class Heap:
    def __init__(self, base, end):
        self.base, self.end = base, end
        self.top = base
        self.live = {}     # debut du bloc -> [taille, appelant, ms de naissance, ne pendant la trace]
        self.inc = 0       # incoherences (operation sur un bloc inconnu, chevauchement)
        self.inc_ex = []

    def bad(self, msg):
        self.inc += 1
        if len(self.inc_ex) < 12:
            self.inc_ex.append(msg)

    def alloc(self, c, size, caller, ms):
        if c in self.live:
            self.bad("malloc %08x deja pris (%d o)" % (c, self.live[c][0]))
        self.live[c] = [size, caller, ms, True]
        if c + size > self.top:
            self.top = c + size

    def free(self, c, size):
        b = self.live.pop(c, None)
        if b is None:
            self.bad("free %08x inconnu" % c)
        elif b[0] != size:
            self.bad("free %08x : %d o au lieu de %d" % (c, size, b[0]))

    def from_snap(self, first, words, keep=None):
        """remplace l'etat par une photo ; garde appelant / naissance des blocs identiques deja connus"""
        live, c, i, chunks, top = {}, first, 0, [], first
        while i < len(words):
            w = words[i]; i += 1
            size = (w & 0x1FFFFF) << 3
            inuse = (w >> 21) & 1
            caller = None
            if (w >> 22) & 1:
                caller = self.cname(words[i]); i += 1
            if size == 0:
                break
            chunks.append((c, size, inuse, caller))
            if inuse:
                old = keep.get(c) if keep else None
                if old and old[0] == size:
                    live[c] = [size, caller if caller is not None else old[1], old[2], old[3]]
                else:
                    live[c] = [size, caller if caller is not None else -1, None, False]
            c += size
            top = c
        return live, chunks, top

    def holes(self):
        """trous libres (debut, taille) ; le dernier va jusqu'a la fin possible du tas (au-dessus du sommet)"""
        ks = sorted(self.live)
        out, cur = [], self.base
        for k in ks:
            if k > cur:
                out.append((cur, k - cur))
            cur = max(cur, k + self.live[k][0])
        if self.end > cur:
            out.append((cur, self.end - cur))
        return out

    def stats(self):
        h = self.holes()
        used = sum(b[0] for b in self.live.values())
        free = sum(s for _, s in h)
        big = max((s for _, s in h), default=0)
        return dict(used=used, free=free, big=big, holes=len(h), h16=sum(1 for _, s in h if s >= 16 * KB),
                    h64=sum(1 for _, s in h if s >= 64 * KB), nblocks=len(self.live))


def pinners(heap, names, top=15, minmerge=16 * KB):
    """groupes de blocs pris (au total < 4 Ko) coinces entre deux trous : leur deplacement rendrait un trou d'au
    moins minmerge octets. Cumul par appelant."""
    ks = sorted(heap.live)
    runs, cur = [], None
    for k in ks:
        s = heap.live[k][0]
        if cur and cur[1] == k:
            cur[1] = k + s; cur[2].append(k)
        else:
            if cur: runs.append(cur)
            cur = [k, k + s, [k]]
    if cur: runs.append(cur)
    by = defaultdict(lambda: [0, 0, 0])  # appelant -> [blocs, octets, octets de trou rendus]
    total = 0
    prev_end = heap.base
    for idx, (a, b, blocks) in enumerate(runs):
        left = a - prev_end
        nxt = runs[idx + 1][0] if idx + 1 < len(runs) else heap.end
        right = nxt - b
        prev_end = b
        if b - a >= 4 * KB or left <= 0 or right <= 0:
            continue
        merged = left + (b - a) + right
        if merged < minmerge:
            continue
        total += merged
        for k in blocks:
            sz, cl = heap.live[k][0], heap.live[k][1]
            e = by[cl]
            e[0] += 1; e[1] += sz; e[2] += merged // len(blocks)
    rows = sorted(by.items(), key=lambda kv: -kv[1][2])[:top]
    return total, [(names(c) if c != -1 else "(petit bloc ne avant la photo)", n, b, m) for c, (n, b, m) in rows]


def survivors(heap, names, top=15):
    by = defaultdict(lambda: [0, 0, 0xFFFFFFFF, 0])
    for k, (sz, cl, ms, born) in heap.live.items():
        if not born:
            continue
        e = by[cl]
        e[0] += 1; e[1] += sz; e[2] = min(e[2], k); e[3] = max(e[3], k + sz)
    rows = sorted(by.items(), key=lambda kv: -kv[1][1])[:top]
    return [(names(c), n, b, lo, hi) for c, (n, b, lo, hi) in rows]


def ascii_map(heap, cols=128, cell=2 * KB):
    """une ligne = cols * cell octets ; '#' pris, '.' libre, '+' surtout pris, '-' surtout libre"""
    start = heap.base & ~(cell - 1)
    end = min(heap.end, max(heap.top, heap.base) + 64 * KB)
    ncell = (end - start + cell - 1) // cell
    usedc = [0] * ncell
    for k, b in heap.live.items():
        a, e = k, k + b[0]
        while a < e:
            i = (a - start) // cell
            if i >= ncell: break
            ce = start + (i + 1) * cell
            usedc[i] += min(e, ce) - a
            a = ce
    out = []
    for r in range(0, ncell, cols):
        row = "".join("#" if u >= cell else "+" if u >= cell // 2 else "-" if u > 0 else "." for u in usedc[r:r + cols])
        out.append("%08x %s" % (start + r * cell, row))
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("trace")
    ap.add_argument("--log")
    ap.add_argument("--elf")
    ap.add_argument("--csv")
    ap.add_argument("--at", type=int, help="carte et morcellement a cet instant (ms) au lieu du pire moment")
    ap.add_argument("--top", type=int, default=15)
    ap.add_argument("--every", type=int, default=2000, help="mesure toutes les N operations")
    a = ap.parse_args()

    raw = open(a.trace, "rb").read()
    if raw[:4] != b"EMHT":
        tr = load_v2(raw)
        if tr:
            report_v2(tr, a)
            return
    hdr, callers, segs, logtext = load(a.trace)
    log = Log(a.log) if a.log else (Log(raw=logtext) if logtext else None)
    names = Names(a.elf, callers)
    cname = lambda i: callers[i] if 0 <= i < len(callers) else 0
    print("Trace %s : version %d, tas %08x-%08x, %d moitie(s), %d enregistrements perdus, %d photos (la plus longue %.1f ms)"
          % (os.path.basename(a.trace), hdr["version"], hdr["base"], hdr["end"], len(segs), hdr["lost"], hdr["snaps"],
             hdr["snapmaxus"] / 1000))

    heap = Heap(hdr["base"], hdr["end"])
    heap.cname = cname
    started = False
    ms = 0
    lastmark = 0
    nops = 0
    samples = []          # (ms, logpos, stats)
    fails = []
    sounds = []
    stalls = []           # (ms, us, tid, op)
    recent = []           # (ms, op) des dernieres operations (activite avant un decrochage)
    checks = []
    labels = {}
    lends = [0, 0]
    worst = None
    pending_at = None
    lostrec = 0
    snapms = []           # instants des photos (le tas est fige pendant ~ la duree de la photo)
    snapnext = False

    def sample(tag=None):
        nonlocal worst
        st = heap.stats()
        samples.append((ms, lastmark, st, tag))
        return st

    for seq, words in segs:
        i = 0
        n = len(words)
        while i + 1 < n:
            w0, w1 = words[i], words[i + 1]
            i += 2
            op = w0 >> 28
            if op == SNAP:
                cnt = w0 & 0xFFFFFF
                flags = (w0 >> 24) & 0xF
                body = words[i:i + cnt]
                i += cnt
                if flags:
                    checks.append((ms, "photo %s : ignoree" % ("tronquee (moitie pleine)" if flags & 1 else "arretee sur un bloc incoherent"), 0, 0, 0))
                    continue
                snapnext = True
                live, chunks, top = heap.from_snap(w1, body, heap.live if started else None)
                if started:
                    snapset = {k: v[0] for k, v in live.items()}
                    mine = {k: v[0] for k, v in heap.live.items()}
                    miss = [k for k in mine if snapset.get(k) != mine[k]]
                    extra = [k for k in snapset if mine.get(k) != snapset[k]]
                    fast = [k for k in extra if snapset[k] <= FASTMAX + 8]
                    checks.append((ms, "photo de controle : %d blocs ; trace : %d blocs" % (len(snapset), len(mine)),
                                   len(miss), len(extra) - len(fast), len(fast)))
                heap.live = live
                heap.base = w1
                heap.top = top
                started = True
                continue
            if not started:
                continue
            if op == TIME:
                ms = w0 & 0x0FFFFFFF
                if snapnext:
                    snapms.append(ms); snapnext = False
                heap.top = max(heap.top, w1) if w1 else heap.top
            elif op == ALLOC:
                c = 0x8C000000 + ((w0 & 0x1FFFFF) << 3) - 8
                heap.alloc(c, ((w1 >> 12) << 3), cname(w1 & 0xFFF), ms)
                nops += 1
                recent.append((ms, 0))
            elif op == FREE:
                c = 0x8C000000 + ((w0 & 0x1FFFFF) << 3) - 8
                heap.free(c, (w1 >> 12) << 3)
                nops += 1
                recent.append((ms, 1))
            elif op == FAIL:
                st = sample("echec")
                fails.append((ms, lastmark, w1, cname(w0 & 0xFFF), st, pinners(heap, names, 8)))
                if not fails[1:]:  # premier refus : l'etat qui compte
                    worst = (ms, lastmark, st, {k: list(v) for k, v in heap.live.items()})
            elif op == MARK:
                lastmark = w1
            elif op == STALL:
                stalls.append((ms, w0 & 0x0FFFFFFF, w1 >> 8, w1 & 0xFF))
            elif op == SOUND:
                sounds.append((w1, w0 & 0x0FFFFFFF, lastmark))
            elif op == LABEL:
                labels[w0 & 0xFF] = w1
            elif op == LEND:
                lends[0] += 1; lends[1] += w1
            elif op == LOST:
                lostrec += w0 & 0x0FFFFFFF
            if len(recent) > 50000:
                del recent[:25000]
            if op in (ALLOC, FREE) and nops % a.every == 0:
                st = sample()
                if not fails and (worst is None or st["free"] - st["big"] > worst[2]["free"] - worst[2]["big"]):
                    worst = (ms, lastmark, st, {k: list(v) for k, v in heap.live.items()})
            if a.at is not None and pending_at is None and ms >= a.at:
                pending_at = (ms, lastmark, heap.stats(), {k: list(v) for k, v in heap.live.items()})
    final = sample("fin")

    def where(pos):
        if not log:
            return ""
        no, txt = log.line(pos)
        return "  [journal l.%s] %s" % (no, txt[:110]) if no else "  " + txt

    print("%d operations rejouees, %d incoherences%s ; %d blocs pris dans la reserve de la sauvegarde (%d Ko)"
          % (nops, heap.inc, (" (ex. : " + "; ".join(heap.inc_ex[:4]) + ")") if heap.inc else "", lends[0], lends[1] // KB))
    for t, msg, miss, extra, fast in checks:
        ok = "concorde" if not miss and not extra else "ECARTS : %d blocs de la trace absents de la photo, %d blocs de la photo absents de la trace" % (miss, extra)
        print("  %8d ms  %s -> %s%s" % (t, msg, ok, (" (+%d petits blocs en fastbins, normal)" % fast) if fast else ""))

    print("\n== Courbe (Ko) ==")
    print("      ms    pris   libre  + grand  trous  >=16K  >=64K   blocs")
    step = max(1, len(samples) // 40)
    for k, (t, pos, st, tag) in enumerate(samples):
        if k % step and not tag:
            continue
        print("%8d %7d %7d %8d %6d %6d %6d %7d %s%s" % (t, st["used"] // KB, st["free"] // KB, st["big"] // KB, st["holes"],
              st["h16"], st["h64"], st["nblocks"], (tag or "").ljust(6), where(pos)))
    if a.csv:
        with open(a.csv, "w") as f:
            f.write("ms;pris;libre;plus_grand;trous;trous16k;trous64k;blocs;ligne\n")
            for t, pos, st, tag in samples:
                no = log.line(pos)[0] if log else ""
                f.write("%d;%d;%d;%d;%d;%d;%d;%d;%s\n" % (t, st["used"], st["free"], st["big"], st["holes"], st["h16"], st["h64"], st["nblocks"], no))
        print("(courbe complete : %s)" % a.csv)

    if fails:
        print("\n== Demandes refusees : %d ==" % len(fails))
        for t, pos, size, cl, st, (tot, rows) in fails[:20]:
            print("%8d ms : %d octets refuses a %s ; libre %d Ko, plus grand trou %d Ko, %d trous%s" % (
                t, size, names(cl), st["free"] // KB, st["big"] // KB, st["holes"], where(pos)))
            for nm, nb, by, mg in rows[:5]:
                print("            coince : %5d blocs %6d Ko  (trous de %5d Ko rendus si deplaces)  %s" % (nb, by // KB, mg // KB, nm))
    else:
        print("\n== Aucune demande refusee dans la trace ==")

    pick = pending_at or worst or (ms, lastmark, final, heap.live)
    heap2 = Heap(heap.base, heap.end)
    heap2.live = pick[3]
    heap2.top = max((k + v[0] for k, v in heap2.live.items()), default=heap.base)
    st = pick[2]
    print("\n== Morcellement a %d ms (%s) : pris %d Ko, libre %d Ko, plus grand trou %d Ko, %d trous ==%s" % (
        pick[0], "instant demande" if pending_at else "premier refus" if fails else "pire moment", st["used"] // KB, st["free"] // KB, st["big"] // KB,
        st["holes"], where(pick[1])))
    tot, rows = pinners(heap2, names, a.top)
    print("Petits groupes de blocs coinces entre deux trous (deplaces, ils rendraient %d Ko d'un seul tenant en plus) :" % (tot // KB))
    for nm, nb, by, mg in rows:
        print("  %6d blocs %7d Ko  trous %7d Ko  %s" % (nb, by // KB, mg // KB, nm))
    hs = sorted((s for _, s in heap2.holes()), reverse=True)
    print("Plus grands trous (Ko) : %s" % " ".join(str(s // KB) for s in hs[:16]))
    print("Trous par taille : " + ", ".join("%s: %d" % (lab, sum(1 for s in hs if lo <= s < hi)) for lab, lo, hi in
          (("<1K", 0, KB), ("1-4K", KB, 4 * KB), ("4-16K", 4 * KB, 16 * KB), ("16-64K", 16 * KB, 64 * KB), (">=64K", 64 * KB, 1 << 30))))

    print("\n== Blocs nes pendant la trace et encore vivants a la fin (par appelant) ==")
    for nm, nb, by, lo, hi in survivors(heap, names, a.top):
        print("  %6d blocs %7d Ko  %08x-%08x  %s" % (nb, by // KB, lo, hi, nm))

    print("\n== Son : %d tours du fil son en retard (>= 20 ms) ==" % len(sounds))
    st_ms = [s[0] for s in stalls]
    rc_ms = [r[0] for r in recent]
    for t, gap, pos in sounds[:40]:
        lo = t - gap // 1000
        j0, j1 = bisect.bisect_left(st_ms, lo), bisect.bisect_right(st_ms, t)
        blk = stalls[j0:j1]
        k0, k1 = bisect.bisect_left(rc_ms, lo), bisect.bisect_right(rc_ms, t)
        photo = any(lo - 2 <= s <= t + 2 for s in snapms)
        print("%8d ms : retard %3d ms ; allocateur : %d operations, %d longues (%.1f ms au total, max %.1f ms)%s%s" % (
            t, gap // 1000, k1 - k0, len(blk), sum(b[1] for b in blk) / 1000, max((b[1] for b in blk), default=0) / 1000,
            " ; PHOTO DE LA TRACE pendant ce retard (a ne pas compter)" if photo else "", where(pos)))
    if stalls:
        big = sorted(stalls, key=lambda s: -s[1])[:10]
        print("Operations les plus longues : " + ", ".join("%.1f ms (%s, fil %d, %d ms)" % (s[1] / 1000, ("malloc", "free", "realloc")[min(s[3], 2)], s[2], s[0]) for s in big))

    print("\n== Carte du tas a %d ms : une ligne = 256 Ko, un caractere = 2 Ko ('#' pris, '+' surtout pris, '-' surtout libre, '.' libre) ==" % pick[0])
    if labels:
        print("   " + ", ".join("%s a %08x" % ({1: "reserve de secours", 2: "reserve de la sauvegarde"}.get(k, k), v) for k, v in labels.items()))
    for ln in ascii_map(heap2):
        print(ln)


if __name__ == "__main__":
    main()
