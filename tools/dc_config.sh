#!/bin/bash
# Genere le config.h ScummVM pour SH4 depuis celui du build hote : tools/dc_config.sh <config.h hote> <config.h sortie>
# Toutes les options USE_* sont desactivees SAUF une petite liste (le build hote d'un utilisateur peut avoir JPEG, ALSA, CURL...).
sed -e 's/^#define HAVE_AMD64.*/#undef HAVE_AMD64/' \
    -e 's/^#undef SCUMM_NEED_ALIGNMENT/#define SCUMM_NEED_ALIGNMENT/' \
    -e 's/^#define SCUMMVM_\(SSE2\|AVX2\)/#undef SCUMMVM_\1/' \
    -e '/^#define USE_\(ZLIB\|RGB_COLOR\|HIGHRES\|BINK\|HMI_AUDIO\|SAVEGAME_TIMESTAMP\|TEXT_CONSOLE_FOR_DEBUGGER\)\b/!s/^#define USE_\([A-Za-z0-9_]*\).*/#undef USE_\1/' \
    -e 's/^#define WITHOUT_SDL/#undef WITHOUT_SDL/' \
    "$1" > "$2"
