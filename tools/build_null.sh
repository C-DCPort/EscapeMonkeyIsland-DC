#!/bin/bash
# Prepare les sources de ScummVM pour le portage Dreamcast et compile une version PC du moteur sans fenetre.
#   tools/build_null.sh   ->  <depot>/../scummvm_null/src    (sources patchees, utilisees par dc/emi/build.sh)
#                             <depot>/../scummvm_null/build/scummvm   (sert a extraire la mise a jour 1.1)
# Prerequis : sudo apt install build-essential zlib1g-dev git
set -e
cd "$(dirname "$0")/.."
ROOT=$PWD
WORK=${WORK:-$ROOT/../scummvm_null}
COMMIT=502dc22   # commit de ScummVM sur lequel s'applique patches/scummvm-emi-dreamcast.patch
mkdir -p "$WORK"
if [ ! -d "$WORK/src/.git" ]; then
	git clone --filter=blob:none https://github.com/scummvm/scummvm.git "$WORK/src"
fi
cd "$WORK/src"
# arbre remis a neuf au commit de reference, puis le patch du portage
git checkout -q -f "$COMMIT"
git clean -q -f -d engines/grim
git apply "$ROOT/patches/scummvm-emi-dreamcast.patch" || { echo "ERREUR : le patch ne s'applique pas"; exit 1; }
# rendu PowerVR et lancement direct : fichiers du depot copies dans le moteur
cp "$ROOT"/dc/gfx_pvr/{gfx_pvr.h,pvr_tex.h,pvr_math.h} engines/grim/
{ echo '#define FORBIDDEN_SYMBOL_ALLOW_ALL'; echo '#define EMI_GFX_PVR'; cat "$ROOT/dc/gfx_pvr/gfx_pvr.cpp"; } > engines/grim/gfx_pvr.cpp
{ echo '#define PVR_STATS'; cat "$ROOT/dc/gfx_pvr/pvr_hal.h"; } > engines/grim/pvr_hal.h
cp "$ROOT/dc/launch/emi_direct.cpp" engines/grim/
mkdir -p "$WORK/build" && cd "$WORK/build"
[ -f config.mk ] || "$WORK/src/configure" --backend=null --disable-all-engines --enable-engine=grim,monkey4 --enable-release \
	--disable-detection-full --disable-mt32emu --disable-fluidsynth --disable-freetype2
make -j"$(nproc)" 2>&1 | tail -3
ls -la "$WORK/build/scummvm"
