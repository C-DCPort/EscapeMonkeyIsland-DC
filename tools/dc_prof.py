#!/usr/bin/env python3
"""Resout les lignes "PROF xx.x% adresse" d'un log Flycast en noms de fonctions et les cumule.
Lignes HEAP (repartition du tas) resolues aussi.
Usage : source /opt/toolchains/dc/kos/environ.sh ; python3 tools/dc_prof.py log.txt dc/emi/emi.elf"""
import re, subprocess, sys, collections
import os
if len(sys.argv) < 3: sys.exit("usage : tools/dc_prof.py <fichier log Flycast> dc/emi/emi.elf")
log, elf = sys.argv[1], sys.argv[2]
import shutil
if not shutil.which("sh-elf-addr2line"):
    sys.exit("sh-elf-addr2line introuvable : lancer d'abord  source /opt/toolchains/dc/kos/environ.sh")
if not os.path.isfile(elf): sys.exit("ELF introuvable : %s" % elf)
if not os.path.isfile(log): sys.exit("log introuvable : %s (chemin complet du fichier enregistre depuis Flycast ?)" % log)
if os.path.getmtime(elf) > os.path.getmtime(log):
    print("ATTENTION : %s est plus recent que %s : le log vient-il bien de ce binaire ? (sinon les noms sont faux)" % (elf, log))
# Plantage (exception SH4 : PC, PR, PILE) et etat des fils (lignes FIL, apres un plantage ou un blocage)
def a2l(addr):
    o = subprocess.run(["sh-elf-addr2line", "-f", "-C", "-i", "-e", elf, "0x%x" % addr], capture_output=True, text=True).stdout.split("\n")
    pairs = [(o[i], o[i + 1].split("/")[-1]) for i in range(0, len(o) - 1, 2)]
    return " <- ".join("%s (%s)" % p for p in pairs[:3]) or "?"
crash = []
for l in open(log, errors="replace"):
    l = l.rstrip("\n")
    m = re.search(r"PC=([0-9a-f]{8}) PR=([0-9a-f]{8})", l)
    if m:
        crash.append("PC %s : %s" % (m.group(1), a2l(int(m.group(1), 16))))
        crash.append("PR %s : %s" % (m.group(2), a2l(int(m.group(2), 16) - 2)))
    elif l.startswith("PILE"):
        for w in l.split()[1:]:
            crash.append("  pile %s : %s" % (w, a2l(int(w, 16) - 2)))
    elif "*** EXCEPTION" in l or "*** PLANTAGE" in l or "*** BLOCAGE" in l or l.startswith("===== FILS"):
        crash.append(l.strip())
    else:
        m = re.match(r"FIL (.*?)\s+etat (\d+) prio (-?\d+) pc ([0-9a-f]{8}) pr ([0-9a-f]{8}) attente (.*)", l)
        if m:
            crash.append("FIL %-16s etat %s prio %s attente %-10s pc %s | pr %s" % (m.group(1), m.group(2), m.group(3), m.group(6),
                a2l(int(m.group(4), 16)), a2l(int(m.group(5), 16) - 2)))
if crash:
    print("\n".join(crash))
pat = re.compile(r"PROF\s+([\d.]+)%\s+([0-9a-f]{8})")
rows = [(float(m.group(1)), m.group(2)) for l in open(log, errors="replace") for m in [pat.search(l)] if m]

# Repartition du tas (lignes HEAP de dc_heap.cpp : L+R+B ou memoire epuisee) : dernier rapport, noms des appelants
hpat = re.compile(r"HEAP\s+(\d+) Ko\s+(\d+) blocs \(max\s+(\d+) Ko\) ([0-9a-f]{8})")
reports_h, cur_h = [], None
for l in open(log, errors="replace"):
    if l.startswith("HEAP tas"):
        cur_h = [l.strip()]; reports_h.append(cur_h)
    else:
        m = hpat.search(l)
        if m and cur_h is not None: cur_h.append(m.groups())
for rep in reports_h:
    hadd = sorted({g[3] for g in rep[1:]})
    # -i : fonctions en ligne (appelant reel) ; une adresse a la fois pour garder l'ordre
    names_h = {}
    for a in hadd:
        o = subprocess.run(["sh-elf-addr2line", "-f", "-C", "-i", "-e", elf, "0x%x" % (int(a, 16) - 2)], capture_output=True, text=True).stdout.split("\n")
        pairs = [(o[i], o[i + 1].split("/")[-1]) for i in range(0, len(o) - 1, 2)]
        names_h[a] = " <- ".join("%s (%s)" % p for p in pairs[:3])
    print("\n" + rep[0])
    for kb, n, mx, a in rep[1:]:
        print("%6s Ko %6s blocs (max %6s Ko)  %s" % (kb, n, mx, names_h[a]))
# demande refusee par new (memoire epuisee) : taille et appelant
for l in open(log, errors="replace"):
    m = re.search(r"HEAP demande refusee : (\d+) octets par ([0-9a-f]{8})", l)
    if m:
        o = subprocess.run(["sh-elf-addr2line", "-f", "-C", "-i", "-e", elf, "0x%x" % (int(m.group(2), 16) - 2)], capture_output=True, text=True).stdout.split("\n")
        pairs = [(o[i], o[i + 1].split("/")[-1]) for i in range(0, len(o) - 1, 2)]
        print("\nnew refuse : %s octets demandes par %s" % (m.group(1), " <- ".join("%s (%s)" % p for p in pairs[:3])))
if reports_h and not rows: sys.exit(0)
if not rows: sys.exit("aucune ligne PROF dans le log")
addrs = sorted({a for _, a in rows})
out = subprocess.run(["sh-elf-addr2line", "-f", "-C", "-e", elf] + ["0x" + a for a in addrs], capture_output=True, text=True).stdout.split("\n")
names = {a: out[2 * i] for i, a in enumerate(addrs)}
files = {a: out[2 * i + 1] for i, a in enumerate(addrs)}
tot = collections.Counter(); n = 0
for pct, a in rows: tot[names[a]] += pct; n += 1
reports = sum(1 for l in open(log, errors="replace") if "PROF total" in l) or 1
print("Fonctions les plus chaudes (moyenne sur %d rapports, les 14 premieres adresses de chaque) :" % reports)
for name, pct in tot.most_common(25):
    print("%6.1f%%  %s" % (pct / reports, name))

# Appelants de memcpy/memset (lignes PROFCALL : registre PR du SH4)
cpat = re.compile(r"PROFCALL\s+([\d.]+)%\s+([0-9a-f]{8})")
crows = [(float(m.group(1)), m.group(2)) for l in open(log, errors="replace") for m in [cpat.search(l)] if m]
if crows:
    caddrs = sorted({a for _, a in crows})
    cout = subprocess.run(["sh-elf-addr2line", "-f", "-C", "-e", elf] + ["0x" + a for a in caddrs], capture_output=True, text=True).stdout.split("\n")
    cnames = {a: cout[2 * i] for i, a in enumerate(caddrs)}
    ctot = collections.Counter()
    for pct, a in crows: ctot[cnames[a]] += pct
    nrep = sum(1 for l in open(log, errors="replace") if "PROFCALL" in l and "echantillons" in l) or 1
    print("\nQui appelle memcpy/memset (moyenne sur %d rapports) :" % nrep)
    for name, pct in ctot.most_common(12):
        print("%6.1f%%  %s" % (pct / nrep, name))

# Par phase : chaque rapport PROF est classe d'apres la ligne PVRSTAT qui le precede
# (video en cours, chargement = moins de 12 images/s sans video, jeu sinon).
phase_pat = re.compile(r"PVRSTAT \d+ img en \d+ ms = ([\d.]+) fps.*video (\d+)")
phase = "jeu"; cur = None; by = collections.defaultdict(collections.Counter); nrep = collections.Counter()
for l in open(log, errors="replace"):
    m = phase_pat.search(l)
    if m:
        fps, vid = float(m.group(1)), int(m.group(2))
        phase = "video" if vid > 0 else ("chargement" if fps < 12 else "jeu")
        continue
    if "PROF total" in l:
        cur = phase; nrep[cur] += 1; continue
    m = pat.search(l)
    if m and cur:
        by[cur][names[m.group(2)]] += float(m.group(1))
for ph in ("chargement", "video", "jeu"):
    if not nrep[ph]: continue
    print("\nPhase %s (%d rapports) :" % (ph, nrep[ph]))
    for name, pct in by[ph].most_common(15):
        print("%6.1f%%  %s" % (pct / nrep[ph], name))

# Profil par ligne de source (lignes PROFPC : adresses exactes echantillonnees, comptes >= 2), pour les rapports
# pris pendant le jeu dans des scenes 3D chargees (>= 1500 triangles par image, hors video, comme le ScummBar).
ppat = re.compile(r"\s([0-9a-f]+):(\d+)")
tris_pat = re.compile(r"PVRSTAT .* tris (\d+) ")
cur_ok = False; fps_ok = False; samples = collections.Counter(); nrep_pc = 0
for l in open(log, errors="replace"):
    m = phase_pat.search(l)
    if m:
        fps, vid = float(m.group(1)), int(m.group(2))
        mt = tris_pat.search(l)
        fps_ok = vid == 0 and fps >= 12 and mt is not None and int(mt.group(1)) >= 1500
        continue
    if "PROF total" in l:
        cur_ok = fps_ok
        if cur_ok: nrep_pc += 1
        continue
    if l.startswith("PROFPC") and cur_ok:
        for a, n in ppat.findall(l):
            samples[0x8c000000 + int(a, 16)] += int(n)
if samples:
    addrs = sorted(samples)
    o = subprocess.run(["sh-elf-addr2line", "-a", "-f", "-C", "-i", "-e", elf] + ["0x%x" % a for a in addrs],
                       capture_output=True, text=True).stdout.split("\n")
    info = {}; i = 0; cur_a = None; chain = []
    def flush():
        if cur_a is not None and chain:
            # ligne dans la fonction englobante (appel en ligne compris), detail le plus interne, fonction englobante
            inner = "" if len(chain) == 1 else "%s %s" % (chain[0][0].split("(")[0], chain[0][1])
            info[cur_a] = (chain[-1][1], inner, chain[-1][0])
    while i < len(o):
        if o[i].startswith("0x"):
            flush(); cur_a = int(o[i], 16); chain = []; i += 1; continue
        if i + 1 < len(o) and o[i]:
            chain.append((o[i], o[i + 1].split("/")[-1].split(" (")[0])); i += 2; continue
        i += 1
    flush()
    tot = sum(samples.values())
    byline = collections.Counter(); byfunc = collections.Counter(); lfunc = {}
    for a, n in samples.items():
        ln, fn, outer = info.get(a, ("?", "?", "?"))
        byline[ln] += n; byfunc[outer] += n
        lfunc.setdefault(ln, collections.Counter())[(outer.split("(")[0] + ("  [en ligne : %s]" % fn if fn else ""))] += n
    print("\nProfil par ligne, scenes 3D chargees (>= 1500 triangles/image) (%d rapports, %d echantillons retenus) :" % (nrep_pc, tot))
    for ln, n in byline.most_common(30):
        print("%6.1f%%  %-26s %s" % (100.0 * n / tot, ln, lfunc[ln].most_common(1)[0][0][:100]))
    print("\nPar fonction englobante :")
    for fn, n in byfunc.most_common(15):
        print("%6.1f%%  %s" % (100.0 * n / tot, fn[:100]))

# Fil de decodage des videos (lignes PROFBG / PROFBGPC de dc_prof_bg, dc_mpeg.cpp) : par fonction et par ligne
bgpat = re.compile(r"PROFBG\s+([\d.]+)%\s+([0-9a-f]{8})")
bgsamples = collections.Counter(); nbg = 0
for l in open(log, errors="replace"):
    if l.startswith("PROFBG fil"):
        nbg += 1
    elif l.startswith("PROFBGPC"):
        for a, n in ppat.findall(l):
            bgsamples[0x8c000000 + int(a, 16)] += int(n)
if bgsamples:
    addrs = sorted(bgsamples)
    o = subprocess.run(["sh-elf-addr2line", "-a", "-f", "-C", "-i", "-e", elf] + ["0x%x" % a for a in addrs],
                       capture_output=True, text=True).stdout.split("\n")
    info = {}; i = 0; cur_a = None; chain = []
    def flushbg():
        if cur_a is not None and chain:
            inner = "" if len(chain) == 1 else "%s %s" % (chain[0][0].split("(")[0], chain[0][1])
            info[cur_a] = (chain[-1][1], inner, chain[-1][0])
    while i < len(o):
        if o[i].startswith("0x"):
            flushbg(); cur_a = int(o[i], 16); chain = []; i += 1; continue
        if i + 1 < len(o) and o[i]:
            chain.append((o[i], o[i + 1].split("/")[-1].split(" (")[0])); i += 2; continue
        i += 1
    flushbg()
    tot = sum(bgsamples.values())
    byfunc = collections.Counter(); byinner = collections.Counter(); byline = collections.Counter()
    for a, n in bgsamples.items():
        ln, inner, outer = info.get(a, ("?", "", "?"))
        byfunc[outer.split("(")[0]] += n
        byinner[(inner.split(" ")[0] if inner else outer.split("(")[0])] += n
        byline[ln] += n
    print("\nFil de decodage des videos (%d rapports PROFBG, %d echantillons PROFBGPC retenus, comptes >= 2) :" % (nbg, tot))
    print("Par fonction (code en ligne compris dans la fonction qui l'appelle) :")
    for fn, n in byfunc.most_common(15):
        print("%6.1f%%  %s" % (100.0 * n / tot, fn[:100]))
    print("\nPar fonction la plus interne (fonctions en ligne separees) :")
    for fn, n in byinner.most_common(15):
        print("%6.1f%%  %s" % (100.0 * n / tot, fn[:100]))
    print("\nPar ligne de source :")
    for ln, n in byline.most_common(25):
        print("%6.1f%%  %s" % (100.0 * n / tot, ln))
