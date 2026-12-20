#!/bin/bash
# Compile emi.elf (Dreamcast) puis cree emi.cdi (Flycast, DreamShell) avec les donnees du jeu (/cd/EMI).
# Usage : dc/emi/build.sh [environ.sh]   donnees : EMI_DATA=<dossier> (defaut ../../../emi_pc)
#           EMI_QUIET=1 : journal sans rapports periodiques (console serie de Flycast)
#           EMI_NOLAZY=1 : squelettes animes tout de suite (sans skellazy), pour comparer
#           EMI_NOLOG=1 : aucune sortie sur le port serie (ni journal, ni messages de KOS) ; implique EMI_QUIET
#           EMI_NOMUSIC=1 : jamais de musique (comparaison des a-coups aux changements de plan)
#           EMI_BOOTARAM=0 : photo du demarrage gardee en RAM (par defaut : en memoire son, 60 Ko de RAM rendus)
#           EMI_HEAPTRACE=1 : trace de chaque malloc / free (VRAM), videe avec le journal dans /sd/emi_heap_NNN.bin (tools/heaptrace.py)
#           EMI_TONE=1 : la 440 Hz d'essai en continu des le demarrage (craquements : donnees ou sortie ?)
#           EMI_SOFTMIX=1 : ancien mixage logiciel (par defaut : voix materielles AICA)
#           Journal en memoire par defaut (gachettes L + R + Y : envoi sur le port serie) ; EMI_LOG_LIVE=1 : au fil de l'eau
#           EMI_LITE=1 : disque de test sans les cinematiques apres l'intro (plus petit, plus vite ecrit)
#           EMI_ANIMVQ=0 : textures animees sans VQ precalculee (tools/emi_animvq.py ; mi-resolution comme avant)
#           EMI_TILVQ=0 : decors sans VQ (tools/emi_tilvq.py) ; EMI_TILVQ_PSNR / _P99 / _MAX : seuils (40 dB, 16, 80)
#           EMI_VQ_PSNR / EMI_VQ_P99 / EMI_VQ_ALPHA : seuils du controle VQ simule (tools/emi_vqcheck.py ; rapport $WORK/animvq/controle/index.html)
# Options : ISO=1 (cree aussi emi.iso, meme contenu que le CDI ; ISO=<dossier> : ecrite dans ce dossier), EMI_WORK=<dossier> (objets et copie des donnees ; defaut ~/emi-dc-build sous WSL)
#           EMI_DCRAW=0 (sans dcraw.m4b, membres des archives decompresses par tools/emi_dcraw.py)
#           EMI_TRACE=1 (trace du chargement des decors sur la carte SD : /sd/emi_trace.txt ; diagnostic de blocage)
#           EMI_DEV=1 (disque sans la musique haute qualite ni les fichiers Windows : plus petit, plus rapide a ecrire)
#           EMI_CDI=<fichier> (defaut <EMI_WORK>/emi.cdi sous WSL), EMI_CDI_COPY=<fichier> (copie,
#           par defaut aucune copie), EMI_EXCLUDE="motif ..." (fichiers exclus du disque, ex. "*.exe *.dll")
cd "$(dirname "$0")"
for f in "$1" /opt/toolchains/dc/kos/environ.sh "$KOS_BASE/environ.sh" "$HOME/kos/environ.sh"; do
	[ -n "$f" ] && [ -f "$f" ] && { source "$f"; echo "environ : $f"; break; }
done
[ -z "$KOS_BASE" ] && { echo "KOS_BASE introuvable : $0 /chemin/vers/environ.sh"; exit 1; }
REPO=$(cd ../.. && pwd)
# Sorties lourdes (objets, copie des donnees, CDI) : sur le disque Linux si le depot est sur un disque Windows
# (/mnt/c, /mnt/e... : acces 5 a 10 fois plus lents sous WSL). EMI_WORK=<dossier> pour choisir, EMI_WORK=. pour l'ancien comportement.
case "$REPO" in /mnt/[a-z]/*) DEF_WORK="$HOME/emi-dc-build" ;; *) DEF_WORK="." ;; esac
WORK=${EMI_WORK:-$DEF_WORK}
mkdir -p "$WORK"; WORK=$(cd "$WORK" && pwd)
if [ "$WORK" = "$PWD" ]; then OUTDIR=build; CDI=${EMI_CDI:-emi.cdi}; STAGE=cd_stage
else
	# CDI (1,5 Go) sur le disque Linux aussi : l'ecrire sur /mnt/e prenait plusieurs minutes. Flycast (Windows) l'ouvre
	# par \\wsl.localhost\... (chemin affiche a la fin). EMI_CDI=emi.cdi (dans dc/emi) pour l'ancien emplacement.
	OUTDIR="$WORK/out"; CDI=${EMI_CDI:-$WORK/emi.cdi}; STAGE="$WORK/cd_stage"
	# premiere fois : reprendre les objets deja compiles (evite une recompilation complete)
	[ ! -d "$OUTDIR" ] && [ -d build ] && { echo "reprise des objets de dc/emi/build -> $OUTDIR"; cp -a build "$OUTDIR"; }
fi
echo "dossier de travail : $WORK"
rm -f emi.elf emi.iso "$CDI"   # pour ne jamais confondre avec un ancien binaire
T0=$SECONDS
# Sources de ScummVM preparees par tools/build_null.sh (patch du portage applique) ; si le patch a change depuis,
# l'arbre est remis au commit de reference et le nouveau patch applique.
SRCDIR="${SRC:-$(cd ../../.. && pwd)/scummvm_null/src}"
PATCH="$REPO/patches/scummvm-emi-dreamcast.patch"
[ -d "$SRCDIR/.git" ] || { echo "sources de ScummVM introuvables ($SRCDIR) : lancer d'abord tools/build_null.sh"; exit 1; }
if ! git -C "$SRCDIR" apply --reverse --check "$PATCH" 2>/dev/null; then
	echo "patch du portage absent ou modifie : sources de ScummVM remises a neuf"
	git -C "$SRCDIR" checkout -q -f 502dc22 && git -C "$SRCDIR" clean -q -f -d engines/grim
	git -C "$SRCDIR" apply "$PATCH" || { echo "ERREUR : $PATCH ne s'applique pas"; exit 1; }
	NEWPATCH=1
fi
# Nouveau patch : les objets ScummVM sont recompiles en entier. Les dependances (.d) ne suffisent pas toujours
# (en-tetes changes sur /mnt/e vus plus anciens que les objets) : ex. maths en ligne -> references indefinies.
if [ -n "$NEWPATCH" ] && [ -d "$OUTDIR/obj" ]; then
	echo "nouveaux patches : recompilation complete de ScummVM"
	rm -rf "$OUTDIR/obj"
fi
# EMI_NOLOG change (aucune sortie serie) : console, point d'entree et rapports recompiles ; implique EMI_QUIET
NL="${EMI_NOLOG:-0}"; [ "$(cat "$OUTDIR/.emi_nolog" 2>/dev/null)" != "$NL" ] && { rm -f "$OUTDIR"/obj/dc_console.o "$OUTDIR"/obj/dc_main.o; mkdir -p "$OUTDIR"; echo "$NL" > "$OUTDIR/.emi_nolog"; }
if [ "$NL" = 0 ]; then unset EMI_NOLOG; else export EMI_QUIET=1; fi
# EMI_NOLAZY change (squelettes animes tout de suite, diagnostic) : squelette et tete recompiles
NZ="${EMI_NOLAZY:-0}"; [ "$(cat "$OUTDIR/.emi_nolazy" 2>/dev/null)" != "$NZ" ] && { rm -f "$OUTDIR"/obj/engines/grim/emi/skeleton.o "$OUTDIR"/obj/engines/grim/emi/costume/emihead.o; mkdir -p "$OUTDIR"; echo "$NZ" > "$OUTDIR/.emi_nolazy"; }
[ "$NZ" = 0 ] && unset EMI_NOLAZY || export EMI_NOLAZY=1
# EMI_QUIET change : les fichiers qui ecrivent les rapports sont recompiles
Q="${EMI_QUIET:-0}"; [ "$(cat "$OUTDIR/.emi_quiet" 2>/dev/null)" != "$Q" ] && { rm -f "$OUTDIR"/obj/dc_backend.o "$OUTDIR"/obj/stubs.o "$OUTDIR"/obj/pvr_hal_kos.o "$OUTDIR"/obj/dc_prof.o; mkdir -p "$OUTDIR"; echo "$Q" > "$OUTDIR/.emi_quiet"; }
[ "$Q" = 0 ] && unset EMI_QUIET
# EMI_SOFTMIX change (ancien mixage logiciel) : le backend son est recompile
# Par defaut (27/11) : voix materielles AICA (musique, repliques et bruitages joues par la puce son : plus de
# mixage ni de limiteur sur le SH4). EMI_SOFTMIX=1 (ou EMI_HWMIX=0) : ancien mixage logiciel (21/11 : le mixage
# materiel ralentissait l'emulation de Flycast au port ; a juger sur vraie console).
SM=0; { [ "${EMI_SOFTMIX:-0}" = 1 ] || [ "${EMI_HWMIX:-1}" = 0 ]; } && SM=1
[ "$(cat "$OUTDIR/.emi_softmix" 2>/dev/null)" != "$SM" ] && { rm -f "$OUTDIR"/obj/dc_backend.o; mkdir -p "$OUTDIR"; echo "$SM" > "$OUTDIR/.emi_softmix"; }
if [ "$SM" = 1 ]; then export EMI_SOFTMIX=1; echo "son : mixage logiciel (EMI_SOFTMIX=1)"; else unset EMI_SOFTMIX; echo "son : voix materielles AICA (EMI_SOFTMIX=1 pour l'ancien mixage logiciel)"; fi
NM="${EMI_NOMUSIC:-0}"; [ "$(cat "$OUTDIR/.emi_nomusic" 2>/dev/null)" != "$NM" ] && { rm -f "$OUTDIR"/obj/dc_backend.o; mkdir -p "$OUTDIR"; echo "$NM" > "$OUTDIR/.emi_nomusic"; }
[ "$NM" = 0 ] && unset EMI_NOMUSIC
BA="${EMI_BOOTARAM:-1}"; [ "$(cat "$OUTDIR/.emi_bootaram" 2>/dev/null)" != "$BA" ] && { rm -f "$OUTDIR"/obj/engines/grim/lua/lsave.o; mkdir -p "$OUTDIR"; echo "$BA" > "$OUTDIR/.emi_bootaram"; }
if [ "$BA" = 1 ]; then export EMI_BOOTARAM=1; echo "photo du demarrage en memoire son (EMI_BOOTARAM=0 pour la garder en RAM)"; else unset EMI_BOOTARAM; fi
HT="${EMI_HEAPTRACE:-0}"; [ "$(cat "$OUTDIR/.emi_heaptrace" 2>/dev/null)" != "$HT" ] && { rm -f "$OUTDIR"/obj/dc_heap.o "$OUTDIR"/obj/dc_console.o "$OUTDIR"/obj/dc_backend.o "$OUTDIR"/obj/pvr_hal_kos.o; mkdir -p "$OUTDIR"; echo "$HT" > "$OUTDIR/.emi_heaptrace"; }
if [ "$HT" = 0 ]; then unset EMI_HEAPTRACE; else export EMI_HEAPTRACE; echo "trace du tas active (EMI_HEAPTRACE=$HT) : L+R+Y ecrit aussi /sd/emi_heap_NNN.bin"; fi
TN="${EMI_TONE:-0}"; [ "$(cat "$OUTDIR/.emi_tone" 2>/dev/null)" != "$TN" ] && { rm -f "$OUTDIR"/obj/dc_backend.o; mkdir -p "$OUTDIR"; echo "$TN" > "$OUTDIR/.emi_tone"; }
[ "$TN" = 0 ] && unset EMI_TONE
SW="${EMI_SHADOWS:-0}"; [ "$(cat "$OUTDIR/.emi_shadows" 2>/dev/null)" != "$SW" ] && { rm -f "$OUTDIR"/obj/gfx_pvr.o; mkdir -p "$OUTDIR"; echo "$SW" > "$OUTDIR/.emi_shadows"; }
if [ "$SW" = 0 ]; then unset EMI_SHADOWS; else export EMI_SHADOWS=1; echo "ombres des personnages actives au demarrage (L + R + haut pour couper)"; fi
TR="${EMI_TRACE:-0}"; [ "$(cat "$OUTDIR/.emi_trace" 2>/dev/null)" != "$TR" ] && { rm -f "$OUTDIR"/obj/dc_console.o; mkdir -p "$OUTDIR"; echo "$TR" > "$OUTDIR/.emi_trace"; }
if [ "$TR" = 0 ]; then unset EMI_TRACE; else export EMI_TRACE=1; echo "trace du chargement des decors sur la carte SD (emi_trace.txt, changements de decor plus lents)"; fi
L="${EMI_LOG_LIVE:-0}"; [ "$(cat "$OUTDIR/.emi_loglive" 2>/dev/null)" != "$L" ] && { rm -f "$OUTDIR"/obj/dc_console.o; mkdir -p "$OUTDIR"; echo "$L" > "$OUTDIR/.emi_loglive"; }
[ "$L" = 0 ] && unset EMI_LOG_LIVE
# Sources Dreamcast modifiees : objets supprimes d'apres leur empreinte (les dates des fichiers de /mnt/e ne suffisent
# pas toujours a make). Un en-tete modifie : tous les objets de dc/ refaits.
mkdir -p "$OUTDIR/obj"
HSUM=$(cat ../gfx_pvr/*.h ../scummvm/*.h ./*.h 2>/dev/null | md5sum | cut -d' ' -f1)
if [ "$(cat "$OUTDIR/.dc_headers" 2>/dev/null)" != "$HSUM" ]; then
	for f in ./*.cpp ./*.c ../gfx_pvr/*.cpp; do rm -f "$OUTDIR/obj/$(basename "${f%.*}").o"; done
	echo "$HSUM" > "$OUTDIR/.dc_headers"
fi
for f in ./*.cpp ./*.c ../gfx_pvr/*.cpp; do
	b=$(basename "${f%.*}"); s=$(md5sum < "$f" | cut -d' ' -f1)
	[ "$(cat "$OUTDIR/.src_$b" 2>/dev/null)" != "$s" ] && { rm -f "$OUTDIR/obj/$b.o"; echo "$s" > "$OUTDIR/.src_$b"; }
done
make -k -j"$(nproc)" OUT="$OUTDIR" > make.log 2>&1
echo "compilation : $((SECONDS - T0)) s"
grep -E "error:|undefined reference|\*\*\*" make.log | sed -e 's/^[^ ]*: //' | sort | uniq -c | sort -rn | head -40
ECH=$(grep -E "^make.*Error" make.log | sed -e 's/.*build\/obj\///' | head -30); [ -n "$ECH" ] && { echo "--- fichiers en echec :"; echo "$ECH"; }
[ -f emi.elf ] || { echo "ECHEC : voir dc/emi/make.log"; exit 1; }
ls -la emi.elf; sh-elf-size emi.elf
# Point d'entree : le code de demarrage de KOS doit rester a 0x8c010000 (hotlayout.ld)
START=$(sh-elf-nm emi.elf | awk '$3=="start"{print $1; exit}')
[ "$START" = "8c010000" ] || { echo "ECHEC : start a 0x$START au lieu de 0x8c010000 (essayer EMI_HOTLAYOUT=0)"; rm -f emi.elf; exit 1; }
DATA=${EMI_DATA:-$(cd ../../.. && pwd)/emi_pc}
find_tool() { command -v "$1" || find "$KOS_BASE/utils" "$KOS_BASE/../kos-ports" -type f -name "$1" -perm -u+x 2>/dev/null | head -1; }
SCRAMBLE=$(find_tool scramble); MAKEIP=$(find_tool makeip); MKISO=$(command -v mkisofs || command -v genisoimage)

# CDI (Flycast, DreamShell) : mkdcdisc met l'ELF et le contenu du dossier de donnees a la racine du disque
T2=$SECONDS
if command -v mkdcdisc >/dev/null && [ -d "$DATA" ]; then
	# mkdcdisc ne suit pas les liens symboliques : copie reelle des donnees (une fois, ~1,2 Go)
	# mkdcdisc -d <dossier> place ce dossier (avec son nom) a la racine : on le nomme donc EMI -> /cd/EMI
	if [ -d "$STAGE" ] && [ ! -d "$STAGE/EMI" ]; then mv "$STAGE" "$STAGE.tmp" && mkdir "$STAGE" && mv "$STAGE.tmp" "$STAGE/EMI"; fi
	if [ ! -d "$STAGE/EMI" ]; then
		mkdir -p "$STAGE"
		if [ "$STAGE" != cd_stage ] && [ -d cd_stage/EMI ]; then echo "copie des donnees (une fois) depuis dc/emi/cd_stage..."; cp -a cd_stage/EMI "$STAGE/EMI"
		else echo "copie des donnees dans $STAGE/EMI (une fois)..."; cp -aL "$DATA" "$STAGE/EMI"; fi
	fi
	DISCDIR="$STAGE/EMI"
	# son PS2 des videos (tools/emi_pss.py dca) : ajoute apres la copie initiale, donc recopie s'il est nouveau
	NDCA=$(cd "$DATA" && find -L . -iname '*.dca' | wc -l)
	echo "son PS2 des videos : $NDCA fichier(s) .dca dans $DATA"
	[ "$NDCA" -eq 0 ] && echo "  (aucun : tools/emi_pss.py dca <iso PS2> <dossier Movies de $DATA>)"
	(cd "$DATA" && find -L . -iname '*.dca' -print) | while read -r f; do
		if [ ! -f "$STAGE/EMI/$f" ] || [ "$DATA/$f" -nt "$STAGE/EMI/$f" ]; then cp -fL "$DATA/$f" "$STAGE/EMI/$f" && echo "son video : ${f#./}"; fi
	done
	# videos reduites <nom>_p.mpg (320x240) et moyennes <nom>_m.mpg (448x336), jouees en cours de partie quand la RAM
	# manque pour la 640x480 : creees ici
	# une fois si ffmpeg est la (tools/emi_mpeg.sh petit, quelques minutes la premiere fois)
	find -L "$DATA" -maxdepth 4 -type d -iname movies -print | while read -r MD; do
		ls "$MD"/*.[mM][pP][gG] >/dev/null 2>&1 || continue
		miss=0
		for b in "$MD"/*.[mM]4[bB]; do
			[ -f "$b" ] || continue
			v=$(basename "$b"); v=${v%.*}
			{ [ -s "$MD/${v}_p.mpg" ] && [ "$MD/${v}_p.mpg" -nt "$b" ] && [ -s "$MD/${v}_m.mpg" ] && [ "$MD/${v}_m.mpg" -nt "$b" ] && [ -s "$MD/${v}_g.mpg" ] && [ "$MD/${v}_g.mpg" -nt "$b" ]; } || miss=$((miss + 1))
		done
		[ $miss -eq 0 ] && continue
		if command -v ffmpeg >/dev/null; then
			echo "videos reduites : $miss a creer dans $MD (tools/emi_mpeg.sh petit)"
			bash "$REPO/tools/emi_mpeg.sh" "$MD" petit || echo "ERREUR : videos reduites non creees"
		else
			echo "ATTENTION : $miss video(s) reduite(s) manquante(s) dans $MD et pas de ffmpeg : les cinematiques en cours de partie seront sautees (sudo apt install ffmpeg)"
		fi
	done
	# cinematiques MPEG-1 (tools/emi_mpeg.sh) : copiees si nouvelles, retirees du disque si absentes de $DATA
	(cd "$DATA" && find -L . -iname '*.mpg' -print) | while read -r f; do
		if [ ! -f "$STAGE/EMI/$f" ] || [ "$DATA/$f" -nt "$STAGE/EMI/$f" ]; then cp -fL "$DATA/$f" "$STAGE/EMI/$f" && echo "video MPEG-1 : ${f#./}"; fi
	done
	(cd "$STAGE/EMI" && find . -iname '*.mpg' -print) | while read -r f; do
		[ -f "$DATA/$f" ] || { rm -f "$STAGE/EMI/$f"; echo "video MPEG-1 retiree : ${f#./}"; }
	done
	# Bink reduit a ses en-tetes dans la copie (plus bas) alors que sa video MPEG n'est plus la : recopie entiere
	(cd "$STAGE/EMI" && find . -ipath '*movies/*.m4b' -size -64k -print) | while read -r f; do
		m="${f%.*}"
		b=$(basename "$m" | tr 'A-Z' 'a-z')
		keep=0; [ "${EMI_MPEG_BINK:-}" = 1 ] && keep=1
		for k in ${EMI_MPEG_BINK:-}; do [ "$(echo "$k" | tr 'A-Z' 'a-z')" = "$b" ] && keep=1; done
		if { [ $keep = 1 ] || ! ls "$STAGE/EMI/$m".[mM][pP][gG] >/dev/null 2>&1; } && [ -f "$DATA/$f" ]; then
			cp -fL "$DATA/$f" "$STAGE/EMI/$f" && echo "Bink entier remis : ${f#./}"
		fi
	done
	# EMI_DEV=1 : disque de developpement sans la musique basse qualite (Textures/mego, non utilisee : la DC joue Textures/spago) ni les fichiers Windows
[ -n "$EMI_DEV" ] && EMI_EXCLUDE="$EMI_EXCLUDE Textures/mego *.exe *.dll *.flt *.asi"
	# EMI_LITE=1 : disque de test plus petit (~450 Mo de moins, image plus vite ecrite) : seules les videos du debut
	# (intro, rocher, menus de Murray) restent ; une cinematique absente est simplement sautee par le jeu (a verifier)
	if [ -n "$EMI_LITE" ]; then
		for v in bank dock dumm ela2 ela3 espy finis gmrr herm home1 home2 melt nose oznx sory; do
			EMI_EXCLUDE="$EMI_EXCLUDE Movies/$v.m4b Movies/$v.dca Movies/$v.mpg"
		done
	fi
	# musique convertie (tools/emi_music.py) : Textures/spago (MP3) n'est plus lue
	if [ -n "$(find -L "$DATA" -ipath '*textures/dcmus/a/1000.m4b' -print -quit)" ]; then
		echo "musique : Textures/dcmus (ADPCM) ; Textures/spago exclue du disque"
		EMI_EXCLUDE="$EMI_EXCLUDE Textures/spago"
		# dcmus ajoutee apres la copie initiale des donnees : recopie
		(cd "$DATA" && find -L . -ipath '*textures/dcmus/*' -type f -print) | while read -r f; do
			if [ ! -f "$STAGE/EMI/$f" ] || [ "$DATA/$f" -nt "$STAGE/EMI/$f" ]; then mkdir -p "$(dirname "$STAGE/EMI/$f")"; cp -fL "$DATA/$f" "$STAGE/EMI/$f"; fi
		done
	else
		echo "musique : Textures/spago (MP3 44 kHz, lourd) ; tools/emi_music.py pour la convertir"
	fi
	# Dictionnaires predefinis des sauvegardes (dc/emi/savedictN.bin, tools/emi_savedict.py ; dc_vmu.cpp) : a la racine
	# des donnees. Tous restent sur le disque (une partie designe le sien par son numero).
	# Modeles de tables des sauvegardes (dc/emi/savetpl.bin, patch savetpl, tools/tests/tplgen/tplgen.sh) : meme
	# endroit ; un ancien fichier garde sous le nom savetpl_<empreinte>.bin sert aux parties ecrites avec lui.
	for f in "$REPO"/dc/emi/savedict*.bin "$REPO"/dc/emi/savetpl*.bin; do
		[ -f "$f" ] && { cmp -s "$f" "$STAGE/EMI/$(basename "$f")" || { cp -f "$f" "$STAGE/EMI/" && echo "fichier des sauvegardes : $(basename "$f")"; }; }
	done
	# Membres des archives deja decompresses (tools/emi_dcraw.py, patch dcraw) : dcraw.m4b, lue avant les archives
	# d'origine (decors, animations, costumes, textures sans zlib). Faite une fois dans la copie des donnees ;
	# EMI_DCRAW=0 pour s'en passer.
	rm -rf "$STAGE/EMI/Textures/dctil"   # ancienne version (decors seuls, fichiers a part)
	# Decors 16 bits de la version PS2 (tools/emi_ps2til.lst : ceux identiques au PC francais, verifies par CRC) :
	# image du disque PS2 (de preference francais : 208 decors ; europeen anglais : 150) ou dossier de ses ARTxxx.M4B.
	# EMI_PS2_DIR=<.iso ou dossier>, sinon "* FR *PS2*.iso", "*PS2*.iso" ou data_ps2/ a cote du depot ; EMI_PS2_DIR=0 : aucun.
	PS2D="${EMI_PS2_DIR:-$(find "$REPO/.." "$REPO" -maxdepth 1 -iname '*[ _-]fr[ _-]*ps2*.iso' 2>/dev/null | head -1)}"
	[ -z "$PS2D" ] && PS2D="$(find "$REPO/.." "$REPO" -maxdepth 1 -iname '*ps2*.iso' 2>/dev/null | head -1)"
	[ -z "$PS2D" ] && PS2D="$(dirname "$(find "$REPO/data_ps2" "$REPO/../data_ps2" "$DATA/ps2" -maxdepth 1 -iname artmon.m4b 2>/dev/null | head -1)")"
	{ [ "$PS2D" = 0 ] || [ "$PS2D" = . ] || [ ! -e "$PS2D" ]; } && PS2D=""
	if [ "${EMI_DCRAW:-1}" = 0 ]; then
		EMI_EXCLUDE="$EMI_EXCLUDE dcraw.m4b"
	elif [ ! -f "$STAGE/EMI/dcraw.m4b" ] || [ ! -f "$STAGE/EMI/dcraw.lst" ] || [ "$REPO/tools/emi_dcraw.py" -nt "$STAGE/EMI/dcraw.m4b" ] \
		|| [ "$REPO/tools/emi_ps2til.lst" -nt "$STAGE/EMI/dcraw.m4b" ] || [ "$REPO/tools/emi_meshstrip.py" -nt "$STAGE/EMI/dcraw.m4b" ] || [ "$REPO/tools/emi_meshdecim.py" -nt "$STAGE/EMI/dcraw.m4b" ] || [ "$REPO/tools/emi_meshdecim.lst" -nt "$STAGE/EMI/dcraw.m4b" ] || [ "$(cat "$STAGE/EMI/dcraw.ps2" 2>/dev/null)" != "$PS2D" ]; then
		echo "archive dcraw.m4b (une fois, quelques minutes)${PS2D:+, decors 16 bits de $PS2D}..."
		python3 "$REPO/tools/emi_dcraw.py" "$STAGE/EMI" "$STAGE/EMI/dcraw.m4b" "$PS2D" && echo "$PS2D" > "$STAGE/EMI/dcraw.ps2" \
			|| { rm -f "$STAGE/EMI/dcraw.m4b"; echo "ERREUR : dcraw.m4b non creee (le jeu lira les archives)"; }
	else
		echo "archive dcraw.m4b : $(du -sh "$STAGE/EMI/dcraw.m4b" | cut -f1)"
	fi
	# 05/12 : videos 640x480 <nom>.mpg hors du disque, sauf EMI_MPEG_FULL (defaut "intro_a intro_b", jouees au
	# demarrage avec toute la RAM ; "all" : toutes gardees). En cours de partie la 640x480 n'est jamais choisie (essai
	# des blocs : refusee a chaque video, journaux 003 a 009), et les quatre tailles portaient le disque a 2,2 Go
	# (CDI de 2,5 Go : au-dela de 2 Go, Flycast le dit invalide). dc_mpeg.cpp joue alors la grande / moyenne / reduite.
	KEEPFULL=" $(echo "${EMI_MPEG_FULL-intro_a intro_b}" | tr 'A-Z' 'a-z') "
	if [ "$KEEPFULL" != " all " ]; then
		NOFULL=$( (cd "$STAGE/EMI" && find . -iname '*.mpg' -print) | while read -r f; do
			b=$(basename "$f"); v=$(echo "${b%.*}" | tr 'A-Z' 'a-z')
			case "$v" in *_p|*_m|*_g|*_[0-9]) continue ;; esac
			case "$KEEPFULL" in *" $v "*) continue ;; esac
			ls "$(dirname "$STAGE/EMI/$f")/${b%.*}"_[pP].[mM][pP][gG] >/dev/null 2>&1 && echo "$b"
		done | tr '\n' ' ')
		[ -n "$NOFULL" ] && EMI_EXCLUDE="$EMI_EXCLUDE $NOFULL"
	fi
	# dcraw.m4b contient tous les membres (bruts ou decompresses) des archives listees dans dcraw.lst : celles-ci
	# quittent le disque (sinon le jeu y est deux fois : gzip + decompresse)
	if [ "${EMI_DCRAW:-1}" != 0 ] && [ -f "$STAGE/EMI/dcraw.m4b" ] && [ -f "$STAGE/EMI/dcraw.lst" ]; then
		EMI_EXCLUDE="$EMI_EXCLUDE dcraw.lst dcraw.ps2 $(tr '\n' ' ' < "$STAGE/EMI/dcraw.lst")"
	fi
	if [ -n "$EMI_EXCLUDE" ]; then
		# Arborescence de liens durs (instantane, aucune copie) privee des fichiers exclus
		rm -rf "$STAGE/disc"; mkdir -p "$STAGE/disc"; cp -al "$STAGE/EMI" "$STAGE/disc/EMI"
		# motif sans "/" : nom de fichier ou de dossier n'importe ou ; avec "/" : chemin depuis la racine des donnees
		for pat in $EMI_EXCLUDE; do
			case "$pat" in */*) t=-ipath; pat="$STAGE/disc/EMI/$pat" ;; *) t=-iname ;; esac
			find "$STAGE/disc/EMI" $t "$pat" -prune -print | while read -r f; do echo "exclu : ${f#$STAGE/disc/EMI/} ($(du -sh "$f" | cut -f1))"; rm -rf "$f"; done
		done
		DISCDIR="$STAGE/disc/EMI"
	fi
	# Cinematiques MPEG-1 (tools/emi_mpeg.sh) : quand Movies/<nom>.mpg est la, <nom>.m4b (Bink, jamais lu) est reduit sur
	# le disque a ses en-tetes (sous-titres SMUSH + en-tete Bink : 4 Ko) ; le fichier des donnees n'est pas touche.
	# EMI_MPEG_BINK=1 : Bink gardes entiers ; EMI_MPEG_BINK="nom1 nom2" : ceux-la seulement (video jouee en boucle :
	# "VIDEO en boucle" dans le journal, jouee par le Bink).
	if [ "${EMI_MPEG_BINK:-}" != 1 ] && [ -n "$(find "$DISCDIR" -ipath '*/movies/*.mpg' -print -quit)" ]; then
		if [ "$DISCDIR" = "$STAGE/EMI" ]; then
			rm -rf "$STAGE/disc"; mkdir -p "$STAGE/disc"; cp -al "$STAGE/EMI" "$STAGE/disc/EMI"; DISCDIR="$STAGE/disc/EMI"
		fi
		python3 - "$DISCDIR" "${EMI_MPEG_BINK:-}" "$STAGE/EMI" <<'PY'
import os, sys, re
root, keep, stage = sys.argv[1], set(x.lower() for x in sys.argv[2].split()), sys.argv[3]
n = gain = 0
for d, _, fs in os.walk(root):
	if os.path.basename(d).lower() != 'movies': continue
	# <nom>.mpg ou, sans lui (640x480 hors du disque, 05/12), <nom>_g / _m / _p.mpg
	mpg = set(re.sub(r'_[gmp]$', '', f[:-4].lower()) for f in fs if f.lower().endswith('.mpg'))
	for f in fs:
		stem = f[:-4].lower()
		if not f.lower().endswith('.m4b') or stem not in mpg or stem in keep: continue
		p = os.path.join(d, f)
		data = open(p, 'rb').read()
		i = data.find(b'BIK')
		if i < 0 or len(data) <= i + 4096: continue
		os.remove(p)                     # lien dur vers la copie des donnees : on le casse avant d'ecrire
		open(p, 'wb').write(data[:i + 4096])
		# meme reduction dans la copie des donnees (cd_stage/EMI) : ~420 Mo de moins sur le disque de WSL ; les
		# originaux restent dans les donnees (recopies si la video MPEG disparait)
		sp = os.path.join(stage, os.path.relpath(p, root))
		if os.path.abspath(sp) != os.path.abspath(p) and os.path.isfile(sp) and os.path.getsize(sp) > i + 4096:
			os.remove(sp)
			open(sp, 'wb').write(data[:i + 4096])
		n += 1; gain += len(data) - (i + 4096)
print("videos MPEG-1 : %d Bink reduits a leurs en-tetes (%d Mo gagnes)" % (n, gain >> 20))
PY
	fi
	# Langue des donnees (taille de artAll.m4b : table de detection de ScummVM) -> dclang.txt, lu au demarrage
	# (langue du moteur, textes de l'ecran d'avertissement de la carte memoire). Absent : francais.
	ART=$(find "$DATA" -maxdepth 1 -iname artAll.m4b | head -1)
	LANGC=""
	if [ -n "$ART" ]; then
		case "$(stat -L -c %s "$ART")" in
			18515664) LANGC=en ;; 18512568) LANGC=de ;; 18513451) LANGC=it ;; 18514404) LANGC=es ;;
			18514420) LANGC=fr ;; 18515747) LANGC=br ;; 18500052) LANGC=ru ;; 18751712) LANGC=pl ;;
		esac
	fi
	rm -f "$DISCDIR/dclang.txt"
	if [ -n "$LANGC" ]; then echo "$LANGC" > "$DISCDIR/dclang.txt"; echo "langue des donnees : $LANGC"
	else echo "langue des donnees inconnue (artAll.m4b) : francais par defaut"; fi
	# Avertissement du debut anime (dcDisclaimer, dc_disc_draw.h) : singe a la longue-vue du generique (artMel.m4b),
	# flammes, etincelles et scintillements (artAll.m4b) -> dcdisc.bin (tools/emi_disclaimer.py, refait si l'outil
	# change). Absent : scene fixe de l'ecran du VMU.
	MEL=$(find "$DATA" -maxdepth 1 -iname artMel.m4b | head -1)
	rm -f "$DISCDIR/dcdisc.bin"
	if [ -n "$ART" ] && [ -n "$MEL" ]; then
		if [ ! -s "$WORK/dcdisc.bin" ] || [ "$REPO/tools/emi_disclaimer.py" -nt "$WORK/dcdisc.bin" ]; then
			python3 "$REPO/tools/emi_disclaimer.py" "$MEL" "$ART" "$WORK/dcdisc.bin" || rm -f "$WORK/dcdisc.bin"
		fi
		[ -s "$WORK/dcdisc.bin" ] && cp -f "$WORK/dcdisc.bin" "$DISCDIR/dcdisc.bin" && echo "avertissement du debut : anime (dcdisc.bin)"
	else echo "ATTENTION : artMel.m4b ou artAll.m4b absent de $DATA : avertissement du debut fixe"; fi
	# Scripts Lua Dreamcast (menus...) ajoutes au monkey4-patch.m4b de ScummVM (copie propre au disque)
	MP=$(find "$DATA" -maxdepth 1 -iname monkey4-patch.m4b | head -1)
	if [ -n "$MP" ]; then
		# Police des sous-titres de la version PS2 (arial14bos.laf, arial13bos.laf de son LOCAL.M4B) : facultative.
		# EMI_PS2_LOCAL=<LOCAL.M4B du disque PS2>, sinon $DATA/ps2/LOCAL.M4B. Absente : sous-titres en Caslon du PC.
		# recherche : EMI_PS2_LOCAL, puis data_ps2/ du depot (<dossier du depot>/../data_ps2), a cote du depot, $DATA/ps2
		PS2L="${EMI_PS2_LOCAL:-$(find "$REPO/data_ps2" "$REPO/../data_ps2" "$DATA/ps2" -maxdepth 1 -iname local.m4b 2>/dev/null | head -1)}"
		PS2X=()
		if [ -n "$PS2L" ] && [ -f "$PS2L" ]; then
			PS2T="$STAGE/ps2font"; rm -rf "$PS2T"; mkdir -p "$PS2T"
			if python3 "$REPO/tools/emi_m4b.py" get "$PS2L" arial14bos.laf "$PS2T/arial14bos.laf" >/dev/null \
				&& python3 "$REPO/tools/emi_m4b.py" get "$PS2L" arial13bos.laf "$PS2T/arial13bos.laf" >/dev/null \
				&& [ -s "$PS2T/arial14bos.laf" ]; then
				printf 'dc_ps2_talk_font = "arial14bos.laf"\ndc_ps2_small_font = "arial13bos.laf"\n' > "$PS2T/dc_ps2font.lua"
				PS2X=("$PS2T/dc_ps2font.lua" "$PS2T/arial14bos.laf" "$PS2T/arial13bos.laf")
				echo "sous-titres : police PS2 arial14bos.laf (de $PS2L)"
			else echo "ATTENTION : polices PS2 absentes de $PS2L : sous-titres en Caslon"; fi
		else echo "sous-titres : police du PC (pas de LOCAL.M4B PS2 : EMI_PS2_LOCAL ou data_ps2/ du depot)"; fi
		# Ecran "Press Start" et ecran des sauvegardes de la version PS2 (dc_menu.lua, fin) : images et costumes pris dans
		# ARTALL.M4B, ARTMEL.M4B et LOCAL.M4B du disque PS2 (meme dossier que LOCAL.M4B). Ranges sous leur nom dans
		# monkey4-patch.m4b (remplacent ceux du PC) ; fx/dcpaper.cosb = fx/paper.cosb PS2 (garde celui du PC pour ses menus).
		# Tout ou rien : si un fichier manque, ecrans du PC.
		if [ ${#PS2X[@]} -gt 0 ]; then
			PS2D=$(dirname "$PS2L")
			PS2A=$(find "$PS2D" -maxdepth 1 -iname artall.m4b | head -1)
			PS2M=$(find "$PS2D" -maxdepth 1 -iname artmel.m4b | head -1)
			PS2G="$STAGE/ps2menu"; rm -rf "$PS2G"; mkdir -p "$PS2G"
			PS2Y=(); ok=1
			# archive:membre[:nom dans monkey4-patch]
			for e in A:cdt.setb M:cdt_bg.til A:fx/mk4logo.cosb A:fx/mk4logo.sprb L:fx/mk4logo.tga \
				A:fx/savescreen.cosb A:fx/save_screen.meshb A:fx/save_screen.sur A:fx/saveload_default.tga \
				A:fx/saveload_bad.tga A:fx/saveload_unavailable.tga L:fx/paper.cosb:fx/dcpaper.cosb L:fx/paper_full.sprb; do
				IFS=: read -r arc mem out <<< "$e"; out=${out:-$mem}
				case $arc in A) f="$PS2A";; M) f="$PS2M";; *) f="$PS2L";; esac
				dst="$PS2G/$(echo "$out" | tr / _)"
				if [ -n "$f" ] && python3 "$REPO/tools/emi_m4b.py" get "$f" "$mem" "$dst" >/dev/null && [ -s "$dst" ] \
					&& { [ "${mem%.meshb}" = "$mem" ] || python3 "$REPO/tools/emi_ps2mesh.py" "$dst" "$dst" >/dev/null; }; then
					# .meshb PS2 : index des faces en 32 bits -> 16 bits comme le PC (tools/emi_ps2mesh.py)
					PS2Y+=("$dst=$out")
				else ok=0; echo "  $mem absent (${f:-archive PS2 introuvable})"; fi
			done
			if [ $ok = 1 ]; then
				printf 'dc_ps2_menus = 1\n' > "$PS2G/dc_ps2menu.lua"
				PS2X+=("$PS2G/dc_ps2menu.lua" "${PS2Y[@]}")
				echo "ecrans PS2 : Press Start et sauvegardes (${#PS2Y[@]} fichiers de $PS2D)"
			else echo "ATTENTION : ecrans PS2 incomplets (ARTALL.M4B, ARTMEL.M4B, LOCAL.M4B dans $PS2D) : ecrans du PC"; fi
			# Aide du Monkey Kombat de la PS2 (dc_menu.lua, fin : dc_mkh_*) : pentagramme, postures, fleches et touches
			# pris dans ARTALL.M4B / ARTMON.M4B (tools/emi_mkhint.py). Sans eux, pas d'aide (dc_mk_hint_assets absent).
			MKH="$STAGE/mkhint"; rm -rf "$MKH"
			if python3 "$REPO/tools/emi_mkhint.py" "$PS2D" "$MKH" && [ -f "$MKH/mkhint.lst" ]; then
				mapfile -t MKHX < "$MKH/mkhint.lst"
				PS2X+=("${MKHX[@]}")
			else echo "ATTENTION : aide du Monkey Kombat PS2 absente (ARTALL.M4B, ARTMON.M4B dans $PS2D)"; fi
			# Ecran d'avertissement du VMU (dc_vmu.cpp) : fond fait avec les images PS2 (sable, logo, tete de mort, coffre,
			# carte au tresor ; tools/emi_gate.py), dcgate.bin a la racine des donnees. Refait si l'outil change.
			if [ -n "$PS2A" ]; then
				if [ ! -s "$WORK/dcgate.bin" ] || [ "$REPO/tools/emi_gate.py" -nt "$WORK/dcgate.bin" ]; then
					python3 "$REPO/tools/emi_gate.py" "$PS2A" "$PS2L" "$WORK/dcgate.bin" || rm -f "$WORK/dcgate.bin"
				fi
				[ -s "$WORK/dcgate.bin" ] && cp -f "$WORK/dcgate.bin" "$DISCDIR/dcgate.bin" && echo "ecran du VMU : fond PS2 (dcgate.bin)"
			fi
		fi
		# Textures des materiaux animes en VQ precalculee (tools/emi_animvq.py, patch animvq) : <nom>.pvq ranges dans
		# monkey4-patch.m4b ; Material::select les prefere au TGA (6 Ko au lieu de 32 pour une 128x128). Faits une fois
		# dans $WORK/animvq (refaits si l'encodeur change) ; EMI_ANIMVQ=0 : aucun (mi-resolution comme avant).
		PVQX=()
		if [ "${EMI_ANIMVQ:-1}" != 0 ]; then
			if python3 "$REPO/tools/emi_animvq.py" "$DATA" "$WORK/animvq" "$MP" && [ -f "$WORK/animvq/animvq.lst" ]; then
				mapfile -t PVQX < "$WORK/animvq/animvq.lst"
			else echo "ATTENTION : textures animees en VQ non faites (mi-resolution comme avant)"; fi
		fi
		# Tuiles des decors en VQ precalculee (tools/emi_tilvq.py, patch tilvq) : seules les tuiles quasi identiques a la
		# tuile 16 bits (controle simule, seuils EMI_TILVQ_PSNR / _P99 / _MAX) ; <decor>.tvq dans monkey4-patch.m4b.
		# Premier build : ~1 s par tuile et par coeur (repris ensuite). EMI_TILVQ=0 : aucune.
		TVQX=()
		if [ "${EMI_TILVQ:-1}" != 0 ]; then
			DCRAW=""; [ -f "$STAGE/EMI/dcraw.m4b" ] && DCRAW="$STAGE/EMI/dcraw.m4b"
			if python3 "$REPO/tools/emi_tilvq.py" "$DATA" "$WORK/tilvq" "$MP" "$DCRAW" && [ -f "$WORK/tilvq/tilvq.lst" ]; then
				mapfile -t TVQX < "$WORK/tilvq/tilvq.lst"
			else echo "ATTENTION : decors en VQ non faits (16 bits comme avant)"; fi
		fi
		python3 "$REPO/tools/emi_dc_patch.py" "$MP" "$DISCDIR/$(basename "$MP")" "$REPO"/dc/lua/*.lua "${PS2X[@]}" "${PVQX[@]}" "${TVQX[@]}" || echo "ERREUR : monkey4-patch.m4b Dreamcast non cree"
	else echo "ATTENTION : monkey4-patch.m4b introuvable dans $DATA"; fi
	echo "donnees sur le disque : $(du -sh "$DISCDIR" | cut -f1)"
	# mkdcdisc recopie tout le disque (~1,5 Go) dans un dossier temporaire avant d'ecrire le CDI : par defaut /tmp,
	# sur le disque virtuel de WSL, qui peut etre plein ("No space left on device"). EMI_TMP=<dossier> ; par defaut
	# <dossier du depot>/../tmp si le depot est sur un disque Windows (WSL), sinon /tmp. EMI_TMP=<dossier> pour choisir. Le dossier est vide apres.
	MKTMP=${EMI_TMP:-}
	NEED=$(( $(du -sLk "$DISCDIR" | cut -f1) + 200000 ))          # Ko : copie du disque + marge
	FREE=$(df -Pk "${TMPDIR:-/tmp}" | awk 'NR==2{print $4}')
	if [ -z "$MKTMP" ] && [ "$FREE" -lt "$NEED" ] && [ -n "$(case "$REPO" in /mnt/[a-z]/*) echo w;; esac)" ]; then
		MKTMP=$(dirname "$REPO")/tmp
		echo "WSL : $((FREE / 1024)) Mo libres pour $((NEED / 1024)) Mo de copie temporaire : copie dans $MKTMP (lent)"
	fi
	[ -n "$MKTMP" ] && mkdir -p "$MKTMP" && echo "dossier temporaire de mkdcdisc : $MKTMP (libre : $(df -h "$MKTMP" | awk 'NR==2{print $4}'))"
	# copie non brouillee du programme sur le disque : relue pour se relancer avant un chargement en jeu (dc_restart.cpp)
	sh-elf-objcopy -R .stack -O binary emi.elf "$DISCDIR/EMIDC.BIN" && echo "EMIDC.BIN : $(( $(stat -c %s "$DISCDIR/EMIDC.BIN") / 1024 )) Ko" ||
		echo "ATTENTION : EMIDC.BIN non ecrit (chargement en jeu sans relance)"
	TMPDIR=${MKTMP:-${TMPDIR:-/tmp}} mkdcdisc -e emi.elf -d "$DISCDIR" -N -n "EMI DC" -o "$CDI" 2>&1 | grep -vE "done, estimate|^\s*$"
	[ -n "$MKTMP" ] && rm -rf "$MKTMP"/*/ 2>/dev/null
	[ -f "$CDI" ] && ls -la "$CDI" || echo "ERREUR : CDI non cree (mkdcdisc -h pour les options)"
	# 05/12 : CDI de 2,5 Go refuse par Flycast ("invalide") ; au-dela de 2 Go (decalages signes sur 32 bits)
	[ -f "$CDI" ] && [ "$(stat -c %s "$CDI")" -gt 2147483647 ] &&
		echo "ATTENTION : CDI de $(( $(stat -c %s "$CDI") / 1048576 )) Mo, plus de 2 Go : Flycast le refuse (EMI_MPEG_FULL, EMI_EXCLUDE)"
	# Copie sur le disque Windows (lecture plus rapide pour Flycast que \\wsl.localhost) : EMI_CDI_COPY=<fichier>
	# (par defaut aucune copie). Dossier absent : pas de copie.
	CDI_COPY=${EMI_CDI_COPY:-}
	if [ -n "$CDI_COPY" ] && [ -f "$CDI" ] && [ -d "$(dirname "$CDI_COPY")" ] && [ "$(realpath "$CDI")" != "$(realpath -m "$CDI_COPY")" ]; then
		cp "$CDI" "$CDI_COPY" && echo "CDI copie : $CDI_COPY" || echo "ERREUR : copie du CDI vers $CDI_COPY"
		command -v wslpath >/dev/null && echo "Flycast (Windows) : $(wslpath -w "$CDI_COPY")"
	else
		command -v wslpath >/dev/null && [ -f "$CDI" ] && echo "Flycast (Windows) : $(wslpath -w "$CDI")"
	fi
	echo "CDI : $((SECONDS - T2)) s"
	# ISO (ISO=1 : dc/emi/emi.iso ; ISO=<dossier> : <dossier>/emi.iso) : meme contenu que le CDI ($DISCDIR :
	# dcraw.m4b, exclusions, monkey4-patch.m4b Dreamcast)
	T1=$SECONDS
	if [ -z "$ISO" ]; then
		echo "ISO non creee (ISO=1 dc/emi/build.sh pour la creer ici, ISO=<dossier> pour l ecrire dans ce dossier)"
	elif [ -n "$SCRAMBLE" ] && [ -n "$MAKEIP" ] && [ -n "$MKISO" ]; then
		rm -rf iso_stage; mkdir -p iso_stage
		ISOF=emi.iso; [ -d "$ISO" ] && ISOF="$ISO/emi.iso"
		sh-elf-objcopy -R .stack -O binary emi.elf emi.bin && "$SCRAMBLE" emi.bin iso_stage/1ST_READ.BIN &&
		ln -s "$(realpath "$DISCDIR")" iso_stage/EMI &&
		rm -f IP.BIN "$ISOF" &&
		( cd iso_stage && "$MAKEIP" -n T-00000 -e V1.000 -a JUE -p E000F10 -g "EMI DC" -c SEGA -b 1ST_READ.BIN ../IP.BIN ) &&
		"$MKISO" -f -V EMI_DC -G IP.BIN -r -J -l -o "$ISOF" iso_stage && ls -la "$ISOF" ||
		echo "ERREUR : ISO non creee"
		echo "ISO : $((SECONDS - T1)) s"
	else
		echo "ISO non creee (outils manquants) : scramble='$SCRAMBLE' makeip='$MAKEIP' mkisofs='$MKISO'"
	fi
else
	echo "CDI non cree : mkdcdisc introuvable ou donnees $DATA manquantes"
fi
