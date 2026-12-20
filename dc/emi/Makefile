# Build Dreamcast d'EMI : sources ScummVM (arbre patche par tools/build_null.sh) + backend DC + GfxPVR.
#   tools/build_null.sh            (une fois : prepare l'arbre ScummVM patche et le build hote)
#   dc/emi/build.sh [environ.sh]   -> emi.elf (+ CDI/ISO)
# Variables : SRC (arbre ScummVM, defaut ../../../scummvm_null/src), HOSTBLD (build hote, defaut ../../../scummvm_null/build)
SRC     ?= $(abspath ../../../scummvm_null/src)
HOSTBLD ?= $(abspath ../../../scummvm_null/build)
PORTS   ?= $(if $(KOS_PORTS),$(KOS_PORTS),$(KOS_BASE)/../kos-ports)
ZLIB    ?= $(PORTS)/zlib/inst
# Garde les en-tetes PVR de l'arbre ScummVM synchronises avec dc/gfx_pvr (sinon : deux definitions de PvrHal)
# (copie seulement si le contenu change : sinon tout ce qui inclut ces en-tetes serait recompile a chaque fois)
$(shell for f in gfx_pvr.h pvr_tex.h pvr_math.h; do cmp -s ../gfx_pvr/$$f $(SRC)/engines/grim/$$f || cp ../gfx_pvr/$$f $(SRC)/engines/grim/$$f; done; \
	{ echo '#define PVR_STATS'; cat ../gfx_pvr/pvr_hal.h; } > $(SRC)/engines/grim/pvr_hal.h.tmp; \
	cmp -s $(SRC)/engines/grim/pvr_hal.h.tmp $(SRC)/engines/grim/pvr_hal.h && rm -f $(SRC)/engines/grim/pvr_hal.h.tmp || mv $(SRC)/engines/grim/pvr_hal.h.tmp $(SRC)/engines/grim/pvr_hal.h)
OUT    ?= build
GFX     = $(abspath ../gfx_pvr)
CCACHE := $(shell command -v ccache 2>/dev/null)
CXX     = $(CCACHE) kos-c++
CC      = $(CCACHE) kos-cc
DEFS    = -DHAVE_CONFIG_H -DNONSTANDARD_PORT -DPOSIX -DRELEASE_BUILD -DENABLE_GRIM=1 -DENABLE_MONKEY4=1 -DEMI_DC -DEMI_GFX_PVR -DNDEBUG -DFORBIDDEN_SYMBOL_ALLOW_ALL
# EMI_QUIET=1 : aucun rapport periodique (SON, PVRSTAT, IO, PROF) ; le journal ne garde que les messages du jeu
ifdef EMI_QUIET
DEFS += -DEMI_QUIET
endif
# EMI_LOG_LIVE=1 : journal envoye au fil de l'eau sur le port serie (sinon : en memoire, L + R + Y pour l'envoyer)
ifdef EMI_LOG_LIVE
DEFS += -DEMI_LOG_LIVE
endif
# EMI_SOFTMIX=1 : ancien son (mixage logiciel 22 kHz -> flux KOS, sur-echantillonnage, limiteur) pour comparer
ifdef EMI_SOFTMIX
DEFS += -DEMI_SOFTMIX
endif
# EMI_NOLOG=1 : aucune sortie sur le port serie (ni journal, ni KOS) ; implique EMI_QUIET
ifdef EMI_NOLOG
DEFS += -DEMI_NOLOG
ifndef EMI_QUIET
DEFS += -DEMI_QUIET
endif
endif
# EMI_NOLAZY=1 : squelettes animes tout de suite (sans l'animation paresseuse de skellazy), pour comparer
ifdef EMI_NOLAZY
DEFS += -DEMI_NO_SKELLAZY
endif
# EMI_NOMUSIC=1 : jamais de musique (comparaison des a-coups aux changements de plan)
ifdef EMI_NOMUSIC
DEFS += -DEMI_NOMUSIC
endif
# EMI_BOOTARAM=1 : photo du demarrage rangee en memoire son (patch bootaram ; par defaut gardee en RAM : test du son
# hache apres un chargement, journal du 01/12)
ifdef EMI_BOOTARAM
DEFS += -DEMI_BOOTARAM
endif
# EMI_HEAPTRACE=1 : trace de chaque malloc / free en VRAM, videe avec le journal (L+R+Y) dans /sd/emi_heap_NNN.bin
# (tools/heaptrace.py). Valeur = taille du tampon : en Mo si < 64 (1 -> 1,5 Mo par defaut), sinon en Ko.
ifdef EMI_HEAPTRACE
DEFS += -DEMI_HEAPTRACE
ifneq ($(EMI_HEAPTRACE),1)
DEFS += -DEMI_HEAPTRACE_KB=$(EMI_HEAPTRACE)
endif
endif
# EMI_TONE=1 : la 440 Hz d'essai joue en continu des le demarrage (diagnostic des craquements)
ifdef EMI_TONE
DEFS += -DEMI_TONE
endif
INCS    = -I$(OUT) -I$(abspath ../third_party/sh4zam/include) -I$(abspath ../scummvm) -I$(SRC) -I$(SRC)/engines -I$(GFX) -I$(ZLIB)/include
OPT     = -Os -fno-math-errno -ffunction-sections -fdata-sections -w
# Options de compilation changees (ici : -fno-math-errno, sqrtf en une instruction fsqrt au lieu de la racine
# logicielle de newlib) : tous les objets du moteur sont refaits une fois (opt.stamp change)
# EMI_LTO=1 : optimisation a l'edition de liens (LTO) sur le code chaud du jeu (maths, moteur 3D, Lua, acteurs) et le
# rendu PVR : appels entre fichiers mis en ligne (DCA3/GTA III : +3 a 5 i/s). Changer EMI_LTO refait tout une fois.
ifdef EMI_LTO
LTO := -flto
endif
OPTSIG := nomatherrno-1$(if $(EMI_LTO),-lto)$(if $(EMI_RECORD),-rec)$(if $(EMI_FACEDIRECT),-fdir)$(if $(EMI_FACECULL_CW),-cw)$(if $(filter 0,$(EMI_FACESTRIPS)),-nofs)$(if $(filter 0,$(EMI_STRIPDIRECT)),-nosd)
$(shell mkdir -p $(OUT); [ "$$(cat $(OUT)/opt.stamp 2>/dev/null)" = "$(OPTSIG)" ] || echo "$(OPTSIG)" > $(OUT)/opt.stamp)
CXXFLAGS_EMI = -std=gnu++17 $(OPT) $(DEFS) $(INCS) -fno-exceptions -MMD -MP
CFLAGS_EMI   = $(OPT) $(DEFS) $(INCS) -MMD -MP

SOURCES := $(filter-out engines/grim/gfx_pvr.cpp engines/grim/emi_direct.cpp backends/midi/seq.cpp graphics/blit/blit-sse2.cpp graphics/blit/blit-avx2.cpp,$(shell cat sources.txt) engines/metaengine.cpp graphics/thumbnail.cpp)
SCUMM_OBJS := $(patsubst %,$(OUT)/obj/%.o,$(basename $(SOURCES)))
# LZMA (sauvegardes VMU) : LZMA SDK, domaine public, sans fils
LZMA_OBJS := $(OUT)/obj/dc_lzma.o $(OUT)/obj/dc_savemem.o $(OUT)/obj/lzma_LzmaEnc.o $(OUT)/obj/lzma_LzmaDec.o $(OUT)/obj/lzma_LzFind.o $(OUT)/obj/lzma_CpuArch.o
OWN_OBJS := $(OUT)/obj/dc_backend.o $(OUT)/obj/dc_main.o $(OUT)/obj/dc_console.o $(OUT)/obj/dc_input.o $(OUT)/obj/dc_prof.o $(OUT)/obj/stubs.o $(OUT)/obj/emi_direct.o $(OUT)/obj/gfx_pvr.o $(OUT)/obj/pvr_hal_kos.o $(OUT)/obj/dc_mp3.o $(OUT)/obj/dc_vmu.o $(OUT)/obj/dc_heap.o $(OUT)/obj/dc_restart.o $(OUT)/obj/dc_hwmix.o $(OUT)/obj/dc_mpeg.o $(OUT)/obj/dc_plm.o $(LZMA_OBJS)

all: emi.elf

# Code chaud des videos (Bink, conversion YUV, DCT/FFT de l'audio Bink) : -O2 plutot que -Os
HOT := video/bink_decoder graphics/yuv_to_rgb math/dct math/fft math/rdft
$(patsubst %,$(OUT)/obj/%.o,$(HOT)): OPT = -O2 -ffast-math -fno-tree-loop-distribute-patterns -ffunction-sections -fdata-sections -w
# Code chaud du jeu : en -Os les petites operations de Math (Vector3d +=, copies, Matrix * ...) restent des appels
# de fonction (et des memcpy) ; le profil en jeu en etait rempli. -O2 (sans -ffast-math) pour les maths, le moteur
# 3D d'EMI (modeles, squelettes, animations), les acteurs, les decors et l'interpreteur Lua.
HOT_GAME := $(filter-out $(HOT),$(basename $(filter math/% engines/grim/emi/% engines/grim/lua/% engines/grim/actor.cpp engines/grim/set.cpp engines/grim/costume.cpp engines/grim/sector.cpp engines/grim/lua_v1_actor.cpp engines/grim/emi/lua_v2_actor.cpp,$(SOURCES))))
$(patsubst %,$(OUT)/obj/%.o,$(HOT_GAME)): OPT = -O2 -fno-math-errno -fno-tree-loop-distribute-patterns -ffunction-sections -fdata-sections -w $(LTO)
# Rendu PVR (transformation des sommets, envoi des primitives) : -O2 aussi
$(OUT)/obj/gfx_pvr.o $(OUT)/obj/pvr_hal_kos.o $(OUT)/obj/dc_mp3.o $(OUT)/obj/dc_hwmix.o: OPT = -O2 -ffast-math -fno-tree-loop-distribute-patterns -ffunction-sections -fdata-sections -w
$(OUT)/obj/gfx_pvr.o $(OUT)/obj/pvr_hal_kos.o: OPT += $(LTO)
# EMI_RECORD=1 : ancien envoi PVR enregistre (2 x 320 Ko, images rejouees pour les captures, utile sous Flycast)
# au lieu de l'envoi direct par tampon de 128 Ko (defaut)
$(OUT)/obj/pvr_hal_kos.o: OPT += $(if $(EMI_RECORD),-DEMI_RECORD)
# EMI_FACEDIRECT=1 : faces des modeles envoyees sommet par sommet dans les store queues (essai log 017 : plus lent)
$(OUT)/obj/pvr_hal_kos.o: OPT += $(if $(EMI_FACEDIRECT),-DEMI_FACEDIRECT)
# Bandes des modeles envoyees entieres, faces arriere eliminees par le PVR (patch facestrips) ; EMI_FACESTRIPS=0 :
# ancien test logiciel par triangle ; EMI_FACECULL_CW=1 : sens d'elimination inverse (si les personnages
# apparaissent "a l'envers", faces avant cachees)
$(OUT)/obj/pvr_hal_kos.o: OPT += $(if $(EMI_FACECULL_CW),-DEMI_FACECULL_CW)
$(OUT)/obj/gfx_pvr.o: OPT += $(if $(filter 0,$(EMI_FACESTRIPS)),-DEMI_NO_FACESTRIPS)
# EMI_SHADOWS=1 : ombres portees des personnages actives au demarrage (sinon coupees ; L + R + haut en jeu)
$(OUT)/obj/gfx_pvr.o: OPT += $(if $(EMI_SHADOWS),-DEMI_SHADOWS)
# EMI_TRACE=1 : trace du chargement des decors sur la carte SD (/sd/emi_trace.txt, dc_console.cpp ; diagnostic, plus lent)
$(OUT)/obj/dc_console.o: OPT += $(if $(EMI_TRACE),-DDC_TRACE_LOAD)
# EMI_STRIPDIRECT=0 : bandes des faces par le tampon de 128 Ko (avant le patch stripdirect) au lieu des store queues
$(OUT)/obj/gfx_pvr.o: OPT += $(if $(filter 0,$(EMI_STRIPDIRECT)),-DEMI_NO_STRIPDIRECT)


$(OUT)/config.h: $(HOSTBLD)/config.h ../../tools/dc_config.sh
	@mkdir -p $(OUT)
	../../tools/dc_config.sh $< $@

$(OUT)/obj/%.o: $(SRC)/%.cpp $(OUT)/config.h $(OUT)/opt.stamp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS_EMI) -c $< -o $@
$(OUT)/obj/%.o: $(SRC)/%.c $(OUT)/config.h $(OUT)/opt.stamp
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_EMI) -c $< -o $@

$(OUT)/obj/dc_backend.o: dc_backend.cpp $(OUT)/config.h
	@mkdir -p $(dir $@); $(CXX) $(CXXFLAGS_EMI) -c $< -o $@
$(OUT)/obj/dc_hwmix.o: dc_hwmix.cpp dc_hwmix.h $(OUT)/config.h
	@mkdir -p $(dir $@); $(CXX) $(CXXFLAGS_EMI) -c $< -o $@
$(OUT)/obj/dc_main.o: dc_main.cpp $(OUT)/config.h
	@mkdir -p $(dir $@); $(CXX) $(CXXFLAGS_EMI) -c $< -o $@
$(OUT)/obj/dc_prof.o: dc_prof.cpp
	@mkdir -p $(dir $@); $(CXX) $(CXXFLAGS_EMI) -c $< -o $@
$(OUT)/obj/dc_input.o: dc_input.cpp $(OUT)/config.h
	@mkdir -p $(dir $@); $(CXX) $(CXXFLAGS_EMI) -c $< -o $@
$(OUT)/obj/dc_console.o: dc_console.cpp
	@mkdir -p $(dir $@); $(CXX) $(CXXFLAGS_EMI) -c $< -o $@
$(OUT)/obj/stubs.o: stubs.cpp
	@mkdir -p $(dir $@); $(CXX) $(CXXFLAGS_EMI) -c $< -o $@
$(OUT)/obj/emi_direct.o: ../launch/emi_direct.cpp $(OUT)/config.h
	@mkdir -p $(dir $@); $(CXX) $(CXXFLAGS_EMI) -c $< -o $@
$(OUT)/obj/gfx_pvr.o: $(GFX)/gfx_pvr.cpp $(OUT)/config.h
	@mkdir -p $(dir $@); $(CXX) $(CXXFLAGS_EMI) -c $< -o $@
$(OUT)/obj/pvr_hal_kos.o: $(GFX)/pvr_hal_kos.cpp
	@mkdir -p $(dir $@); $(CXX) $(CXXFLAGS_EMI) -c $< -o $@
$(OUT)/obj/dc_vmu.o: dc_vmu.cpp dc_gate_draw.h dc_gate_text.h $(OUT)/config.h
	@mkdir -p $(dir $@); $(CXX) $(CXXFLAGS_EMI) -c $< -o $@
$(OUT)/obj/dc_restart.o: dc_restart.cpp dc_savemem.h
	@mkdir -p $(dir $@); $(CXX) $(CXXFLAGS_EMI) -c $< -o $@
$(OUT)/obj/dc_heap.o: dc_heap.cpp
	@mkdir -p $(dir $@); $(CXX) $(CXXFLAGS_EMI) -O2 -c $< -o $@
$(OUT)/obj/dc_savemem.o: dc_savemem.c dc_savemem.h
	@mkdir -p $(dir $@); $(CC) -O2 -c $< -o $@
$(OUT)/obj/dc_lzma.o: dc_lzma.c
	@mkdir -p $(dir $@); $(CC) -O2 -DZ7_ST -c $< -o $@
$(OUT)/obj/lzma_%.o: ../third_party/lzma/%.c
	@mkdir -p $(dir $@); $(CC) -O2 -DZ7_ST -w -c $< -o $@
# Cinematiques MPEG-1 (prototype) : pl_mpeg (third_party/pl_mpeg, MIT), C, -O2
$(OUT)/obj/dc_plm.o: dc_plm.c dc_plm.h dc_mpeg_file.h ../third_party/pl_mpeg/pl_mpeg.h
	@mkdir -p $(dir $@); $(CC) -O2 -ffast-math -fno-tree-loop-distribute-patterns -w -I../third_party/pl_mpeg -c $< -o $@
$(OUT)/obj/dc_mpeg.o: dc_mpeg.cpp dc_plm.h dc_mpeg_ref.h ../third_party/pl_mpeg/pl_mpeg.h
	@mkdir -p $(dir $@); $(CXX) $(CXXFLAGS_EMI) -O2 -I../third_party/pl_mpeg -c $< -o $@
# Decodeur MP3 de la musique (minimp3) : calcul flottant, -O2 -ffast-math
$(OUT)/obj/dc_mp3.o: dc_mp3.cpp $(OUT)/config.h
	@mkdir -p $(dir $@); $(CXX) $(CXXFLAGS_EMI) -c $< -o $@

-include $(SCUMM_OBJS:.o=.d) $(OWN_OBJS:.o=.d)

# Fonctions chaudes regroupees dans .text (hotlayout.ld, ld >= 2.43) : moins de conflits dans le cache d'instructions
# (8 Ko, correspondance directe). EMI_HOTLAYOUT=0 : ordre normal, pour comparer.
HOTLD := -Wl,--section-ordering-file=hotlayout.ld
emi.elf: $(SCUMM_OBJS) $(OWN_OBJS) hotlayout.ld
	$(CXX) $(if $(EMI_LTO),-flto=auto -O2 -fno-tree-loop-distribute-patterns) $(if $(filter 0,$(EMI_HOTLAYOUT)),,$(HOTLD)) -Wl,--wrap=fopen -Wl,--wrap=cdrom_stream_start -Wl,--wrap=malloc,--wrap=free,--wrap=realloc,--wrap=calloc -Wl,--gc-sections -Wl,-Map,$(OUT)/emi.map -o $@ $(SCUMM_OBJS) $(OWN_OBJS) -L$(ZLIB)/lib -lkosfat -lm -lz

size: emi.elf
	sh-elf-size emi.elf

clean:
	-rm -rf $(OUT) emi.elf
