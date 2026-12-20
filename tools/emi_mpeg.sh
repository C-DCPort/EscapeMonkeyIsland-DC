#!/bin/bash
# Cinematiques MPEG-1 pour pl_mpeg (dc/emi/dc_mpeg.cpp), a partir du Bink PC (meilleure definition et couleurs que
# le master PS2).
#   tools/emi_mpeg.sh <dossier Movies des donnees> all              toutes les cinematiques (pour le jeu), + reduites
#   tools/emi_mpeg.sh <dossier Movies des donnees> petit            videos reduites <nom>_p.mpg seulement
#   tools/emi_mpeg.sh <dossier Movies des donnees> [nom] [debit _2]  une video + sa comparaison (nom : intro_a)
# Ecrit, a 15 i/s (code de cadence non officiel 13, lu par notre pl_mpeg), 640x480, debit constant 1,8 Mb/s, encodage
# soigne (decisions par debit-distorsion, trellis), une image B entre deux images de reference (I B P B P ...) :
#   <nom>.mpg   : la video jouee par le jeu a la place de <nom>.m4b (le son reste <nom>.dca, tools/emi_pss.py dca)
#   <nom>_2.mpg : (une video seulement) comparaison, jouee juste apres SANS saut d'images B (une image en retard
#                 s'affiche en retard), puis ecran de mesures et journal sur la carte SD ; par defaut la meme video
#                 que <nom>.mpg (copie) ; un 3e argument (ex. 2400k) l'encode a un autre debit.
#                 Pour revenir au jeu normal : supprimer <nom>_2.mpg.
# all : n'encode que les videos dont le .mpg manque ou est plus ancien que le .m4b ; ne touche pas aux _2.mpg.
# Les images B ne servent de reference a aucune autre : le lecteur les saute sans les decoder quand son avance
# tombe (fondus couteux), l'heure des autres images ne change pas.
set -e
OUT=$1; NAME=${2:-intro_a}; RATE2=${3:-1800k}
[ -d "$OUT" ] || { echo "usage : $0 <dossier Movies> [all | nom [debit _2]]"; exit 1; }
TMP=$(mktemp -d); trap 'rm -rf "$TMP"' EXIT
# 4e argument : filtre video (ex. scale=320:240 pour les videos reduites <nom>_p.mpg)
enc() { out=$1; rate=$2; bf=$3; vf=${4:+-vf $4}; ffmpeg -hide_banner -loglevel error -y -i "$TMP/v.bik" -an $vf -r 15 -strict -1 -c:v mpeg1video \
	-b:v $rate -minrate $rate -maxrate $rate -bufsize $((${rate%k} / 2))k -g 30 -bf $bf -mbd rd -trellis 2 -cmp 2 -subcmp 2 -f mpeg "$out.tmp"
	mv "$out.tmp" "$out"
	echo "$out : $(( $(stat -c%s "$out") / 1024 )) Ko"; }
# en-tete SMUSH (sous-titres) avant le Bink : on ne garde que le Bink
bink() { python3 -c "import sys; d=open(sys.argv[1],'rb').read(); i=d.find(b'BIK'); open(sys.argv[2],'wb').write(d[i:])" "$1" "$TMP/v.bik"; }

# Videos reduites <nom>_p.mpg (320x240, 600 kb/s) moyennes <nom>_m.mpg (448x336, 1200 kb/s) et grandes
# <nom>_g.mpg (512x384, 1500 kb/s) : jouees en cours
# de partie, la plus grande que la RAM permet (dc_mpeg.cpp), quand la RAM libre ne suffit pas
# pour la 640x480 (~4 Mo ; journal 018 : video de la banque sautee). dc_mpeg.cpp les choisit seul.
#   tools/emi_mpeg.sh <dossier Movies> petit    (aussi fait par "all")
petit() {
	shopt -s nullglob nocaseglob
	local n=0 t0=$SECONDS b v m
	for b in "$OUT"/*.m4b; do
		v=$(basename "$b"); v=${v%.*}
		m="$OUT/${v}_p.mpg"
		mm="$OUT/${v}_m.mpg"
		mg="$OUT/${v}_g.mpg"
		if [ -s "$m" ] && [ "$m" -nt "$b" ] && [ -s "$mm" ] && [ "$mm" -nt "$b" ] && [ -s "$mg" ] && [ "$mg" -nt "$b" ]; then continue; fi
		bink "$b"
		{ [ -s "$m" ] && [ "$m" -nt "$b" ]; } || enc "$m" 600k 1 scale=320:240
		# moyenne 448x336 (04/12) : jouee quand il reste ~2,8 Mo libres (journal 002 : 3,6 Mo a la banque)
		{ [ -s "$mm" ] && [ "$mm" -nt "$b" ]; } || enc "$mm" 1200k 1 scale=448:336
		# grande 512x384 (04/12) : jouee des ~3,2 Mo libres
		{ [ -s "$mg" ] && [ "$mg" -nt "$b" ]; } || enc "$mg" 1500k 1 scale=512:384
		n=$((n + 1))
	done
	echo "$n video(s) reduite(s) en $((SECONDS - t0)) s"
}
if [ "$NAME" = petit ]; then petit; exit 0; fi

if [ "$NAME" = all ]; then
	shopt -s nullglob nocaseglob
	n=0; t0=$SECONDS
	for b in "$OUT"/*.m4b; do
		v=$(basename "$b"); v=${v%.*}
		m="$OUT/$v.mpg"
		if [ -s "$m" ] && [ "$m" -nt "$b" ]; then echo "$v : deja converti"; continue; fi
		bink "$b"
		enc "$m" 1800k 1
		n=$((n + 1))
	done
	echo "$n video(s) convertie(s) en $((SECONDS - t0)) s"
	petit
	echo "total : $(du -ch "$OUT"/*.mpg | tail -1 | cut -f1)"
	cmp=("$OUT"/*_[0-9].mpg)
	[ ${#cmp[@]} -gt 0 ] && echo "comparaison encore active (a supprimer pour le jeu normal) : ${cmp[*]##*/}"
	exit 0
fi

BINK=$(find -L "$OUT/" -maxdepth 1 -iname "$NAME.m4b" | head -1)
[ -n "$BINK" ] || { echo "pas de $NAME.m4b dans $OUT"; exit 1; }
rm -f "$OUT/$NAME.mpg" "$OUT/${NAME}"_[0-9].mpg
bink "$BINK"
enc "$OUT/$NAME.mpg" 1800k 1
if [ "$RATE2" = 1800k ]; then cp "$OUT/$NAME.mpg" "$OUT/${NAME}_2.mpg"; echo "$OUT/${NAME}_2.mpg : copie de $NAME.mpg"
else enc "$OUT/${NAME}_2.mpg" "$RATE2" 1; fi
