#!/bin/bash
# Prepare le dossier de donnees PC pour ScummVM : liens vers MonkeyData + local.m4b (qui est dans MonkeyInstall).
#   tools/prep_pc.sh "$PWD/data" "$PWD/emi_pc"
# Il faut en plus MonkeyUpdate.exe (patch officiel de ta langue) dans le dossier de sortie.
set -e
SRC=${1:?dossier data (contient Monkey4/)}; OUT=${2:?dossier de sortie}
mkdir -p "$OUT"
for f in "$SRC"/Monkey4/MonkeyData/*; do ln -sfn "$f" "$OUT/$(basename "$f")"; done
ln -sfn "$SRC/Monkey4/MonkeyInstall/local.m4b" "$OUT/local.m4b"
ls "$OUT" | head -40
[ -f "$OUT/MonkeyUpdate.exe" ] || echo "ATTENTION : MonkeyUpdate.exe absent de $OUT (patch officiel requis par ScummVM)"
