#include "pvr_hal_kos.h"
#include <sh4zam/shz_mem.h> // shz_dcache_alloc_line (MOVCA.L)
#include <string.h>
#include <dc/pvr.h>
#include <kos.h>
#include <kos/dbglog.h>
#include <stdio.h>
#include <dc/sq.h>
#include <dc/asic.h>
// Reperes de blocage a l'ecran (dc_console.cpp, actifs si /sd/emi_reperes.txt existe)
extern "C" volatile int g_dcCrumbOn;
extern "C" void dc_crumb_draw(int slot, int code);
extern "C" int dc_crumb_main();
#define DC_CRUMB(s, c) do { if (g_dcCrumbOn) dc_crumb_draw((s), (c)); } while (0)
extern "C" void dc_crumb_redraw();
namespace { void dcPvrHookEvents(); } // defini plus bas (evenements du PVR)
extern "C" volatile int g_dcInRender; // dc/emi/dc_prof.cpp
extern uint32_t emi_gfx_cnt[8];
extern uint32_t g_emiBinkMs[4]; // video/bink_decoder.cpp (patch binkprof)

static int kosFmt(PvrTex::Fmt f) {
	switch (f) {
	case PvrTex::RGB565: return PVR_TXRFMT_RGB565;
	case PvrTex::ARGB4444: return PVR_TXRFMT_ARGB4444;
	default: return PVR_TXRFMT_ARGB1555;
	}
}

// PVR tenu par le lecteur de cinematiques MPEG (fil a part) : le moteur continue (scripts, sons) sans rien soumettre
static volatile bool g_pvrHold = false;
extern "C" void dc_perf_frame(unsigned, unsigned, unsigned, unsigned, unsigned) __attribute__((weak));
static uint64_t s_prevEnd = 0; // fin de l'image precedente (IMAGE LENTE) ; remis a 0 par les images tenues par la video
// Ecritures en VRAM du jeu (textures) et conversion YUV de la video (DMA vers le convertisseur) jamais en meme temps
// pendant une video en fond (prudence : avant, un seul fil faisait les deux)
mutex_t g_dcPvrBusMtx = MUTEX_INITIALIZER;
struct PvrBusLock {
	bool on;
	PvrBusLock() : on(g_pvrHold) { if (on) mutex_lock(&g_dcPvrBusMtx); }
	~PvrBusLock() { if (on) mutex_unlock(&g_dcPvrBusMtx); }
};
extern volatile uint32_t g_dcBeatGame; // dc_console.cpp : chien de garde (une image du jeu)
static PvrHalKos *s_halInst = nullptr;
void dcPvrHold(bool on) { if (s_halInst) s_halInst->hold(on); else g_pvrHold = on; }
// 02/12 (log 024, Lucre apres une longue partie : fenetre de 64 Ko du codeur refusee, VRAM libre 666 Ko morcelee,
// partie trop grosse pour le VMU) : VRAM pour les grosses tables du codeur LZMA, avec eviction du decor (dc_lzma.c)
extern "C" void *dc_pvr_borrow_vram(size_t bytes) { return s_halInst ? s_halInst->borrowVram(bytes) : nullptr; }

// Trace des changements de decor (gfx_pvr.cpp, destroyBitmap) : chaque image des ~2 s suivantes au journal (duree,
// attente du PVR, rendus termines par le materiel, decors dessines, images tenues ou jetees). Diagnostic du
// 01/12 : sur la vraie console, scene avant / scene apres qui alternent 3-4 fois sur l'ile de Lucre.
namespace { extern volatile uint32_t g_pvrTrDone, g_pvrRnDone; } // plus bas : fins de liste TA / de rendu (interruptions)
static int s_traceLeft = 0, s_traceN = 0;
static char s_traceBg[2][40];
static int s_traceBgN = 0;
static uint64_t s_traceLast = 0;
static uint32_t s_traceRn = 0, s_traceTr = 0;
extern "C" void dcPvrTraceFrames(int n) {
	if (s_traceLeft <= 0) { s_traceN = 0; s_traceLast = timer_ms_gettime64(); s_traceRn = g_pvrRnDone; s_traceTr = g_pvrTrDone; }
	s_traceLeft = n;
	fprintf(stderr, "TRANSITION debut (decor libere) : %d images suivies\n", n);
}
extern "C" bool dcPvrTracing() { return s_traceLeft > 0; }
extern "C" void dcPvrTraceBitmap(const char *name) {
	if (s_traceBgN < 2 && name) {
		for (int i = 0; i < s_traceBgN; i++) if (!strcmp(s_traceBg[i], name)) return;
		strncpy(s_traceBg[s_traceBgN], name, sizeof s_traceBg[0] - 1);
		s_traceBg[s_traceBgN][sizeof s_traceBg[0] - 1] = 0;
		s_traceBgN++;
	}
}
static void dcPvrTraceFrame(const char *what, uint32_t waitMs, uint32_t verts) {
	if (s_traceLeft <= 0) return;
	s_traceLeft--;
	const uint64_t t = timer_ms_gettime64();
	fprintf(stderr, "TRANSITION %d %s : +%u ms, attente PVR %u ms, rendus finis +%u, listes TA +%u, sommets %u, decor %s%s%s\n",
		s_traceN++, what, (unsigned)(t - s_traceLast), (unsigned)waitMs, (unsigned)(g_pvrRnDone - s_traceRn),
		(unsigned)(g_pvrTrDone - s_traceTr), (unsigned)verts, s_traceBgN ? s_traceBg[0] : "-", s_traceBgN > 1 ? " + " : "",
		s_traceBgN > 1 ? s_traceBg[1] : "");
	s_traceLast = t;
	s_traceRn = g_pvrRnDone;
	s_traceTr = g_pvrTrDone;
	s_traceBgN = 0;
}
void PvrHalKos::hold(bool on) {
	if (on && !g_pvrHold && _sceneOpen) { // scene du moteur en cours : on la termine telle quelle
		flushPrims();
		pvr_list_finish();
		pvr_scene_finish();
		_sceneOpen = false;
	}
	if (on) yuvSync();
	g_pvrHold = on;
}

extern bool (*g_pvrVramPurge)();
extern bool (*g_pvrVideoRelease)();
void dcPvrMakeRoom(size_t bytes) { if (s_halInst) s_halInst->makeRoom(bytes); }
void PvrHalKos::makeRoom(size_t bytes) {
	if (pvr_mem_available() >= bytes) return;
	const uint32_t before = (uint32_t)pvr_mem_available();
	pvr_wait_render_done(); // la derniere scene du jeu ne lit plus ses textures
	for (int i = 0; pvr_mem_available() < bytes && g_pvrVramPurge && i < 256 && g_pvrVramPurge(); i++) {}
	if (pvr_mem_available() < bytes && g_pvrVideoRelease) g_pvrVideoRelease();
	unsigned n = 0;
	while (pvr_mem_available() < bytes) {
		uint32_t best = 0;
		for (uint32_t i = 1; i < _tex.size(); i++) {
			const PvrHalKosTex &t = _tex[i];
			if (t.live && t.evictable && (!best || (int32_t)(t.last - _tex[best].last) < 0)) best = i;
		}
		if (!best) break;
		PvrHalKosTex &t = _tex[best];
		pvr_mem_free(t.ptr);
		_used -= pvrTexBytes(t);
		t.live = false; t.ptr = nullptr; t.evicted = true;
		_nEvict++; n++;
		if (_curTex == best) _curBlend = _curDepth = -1;
	}
	fprintf(stderr, "PVR place pour la video : %u Ko libres -> %u Ko (%u textures du decor evincees, rechargees ensuite)\n",
		(unsigned)(before / 1024), (unsigned)(pvr_mem_available() / 1024), n);
}

size_t PvrHalKos::vramFree() const { return pvr_mem_available(); }

void PvrHalKos::idleFrame() {
	g_dcBeatGame = g_dcBeatGame + 1;
	if (s_traceLeft > 0) dcPvrTraceFrame("sans rendu (image tenue)", 0, 0);
	if (g_pvrHold) thd_sleep(45);
}

PvrHalKos::PvrHalKos() : _used(0), _inFrame(false), _curTex(0), _curBlend(-1), _curDepth(-1) {
	s_halInst = this;
	_tex.push_back({nullptr, 0, 0, 0, false}); // handle 0 = invalide / sans texture
}

PvrHalKos::~PvrHalKos() { shutdown(); }

#ifdef EMI_HEAPTRACE
extern "C" void dc_heaptrace_init();
#endif
bool PvrHalKos::init() {
	pvr_init_params_t p;
	memset(&p, 0, sizeof p);
	// Ordre des listes : OP, OP mod, TR, TR mod, PT. Seule la liste TR est utilisee.
	p.opb_sizes[PVR_LIST_OP_POLY] = PVR_BINSIZE_0;
	p.opb_sizes[PVR_LIST_OP_MOD] = PVR_BINSIZE_0;
	p.opb_sizes[PVR_LIST_TR_POLY] = PVR_BINSIZE_32;
	p.opb_sizes[PVR_LIST_TR_MOD] = PVR_BINSIZE_0;
	p.opb_sizes[PVR_LIST_PT_POLY] = PVR_BINSIZE_0;
	// Log 007 (Melee, menu Start devant la tour) : tampon des parametres du TA plein (erreur "param"), rendu jamais
	// termine ensuite (KOS 2.3 lance quand meme le rendu d'une liste debordee). Mesure : ~200 Ko pour la scene de la
	// tour seule (6500 sommets), jusqu'a 256 Ko au bar ; 384 Ko ne laissaient pas de marge. 640 Ko (KOS en reserve
	// 2 exemplaires : +512 Ko de VRAM), compenses en partie par les blocs de debordement de la liste d'objets.
	p.vertex_buf_size = 640 * 1024;
	p.autosort_disabled = 1;          // ordre de soumission = ordre de dessin (peintre, comme TinyGL)
	// 3 -> 8 (logs 002/003 du 29/11, Melee : menu Start par-dessus un groupe de personnages proches de la camera,
	// puis plus aucun rendu termine) : plus d'objets par tuile possibles avant le debordement de la liste d'objets
	// du TA (~19 Ko de VRAM par bloc supplementaire).
	// Log 007 : 20 Ko au plus de debordement utilises sur 300 Ko avec 8 blocs -> 3 (~110 Ko, ~375 Ko de VRAM rendus).
	p.opb_overflow_count = 3;
	const bool ok = pvr_init(&p) == 0;
	if (ok) dcPvrHookEvents();
#ifdef EMI_HEAPTRACE
	if (ok) dc_heaptrace_init(); // trace du tas en VRAM (dc_heap.cpp)
#endif
#ifdef EMI_RECORD
	_direct = false;
#endif
	// Mode direct : 128 Ko au lieu de 2 x 320 Ko (512 Ko de RAM rendus au jeu)
	_recCap = _direct ? (uint32_t)kStageMax : (uint32_t)kRecMax;
	if (_direct) {
		if (!_rec[0]) _rec[0] = (uint8_t *)aligned_alloc(32, (size_t)_recCap * 32);
		_rec[1] = _rec[0];
	} else {
		for (int i = 0; i < 2; i++)
			if (!_rec[i]) _rec[i] = (uint8_t *)aligned_alloc(32, (size_t)_recCap * 32);
	}
	fprintf(stderr, "PVR envoi %s (tampon %u Ko)\n", _direct ? "direct au fil de l'eau, captures par copie de l'image affichee" :
	        "enregistre (images rejouables pour les captures)", (unsigned)(_recCap * 32 * (_direct ? 1 : 2) / 1024));
	fprintf(stderr, "PVR init=%d, VRAM libre pour textures : %u Ko\n", (int)ok, (unsigned)(pvr_mem_available() / 1024));
	return ok;
}

void PvrHalKos::shutdown() {
	for (size_t i = 1; i < _tex.size(); i++)
		if (_tex[i].live) { if (!_tex[i].view) pvr_mem_free(_tex[i].ptr); _tex[i].live = false; }
	if (_cap) { pvr_mem_free(_cap); _cap = nullptr; }
	_capViews = 0;
	_used = 0;
}

bool PvrHalKos::evictOne() {
	// Libere la texture evictable (decor) la plus anciennement dessinee, inutilisee depuis au moins 2 images :
	// entre deux images (_frame vient d'avancer), "pas dessinee a l'image courante" visait aussi le decor affiche.
	uint32_t best = 0;
	for (uint32_t i = 1; i < _tex.size(); i++) {
		const PvrHalKosTex &t = _tex[i];
		if (t.live && t.evictable && (int32_t)(_frame - t.last) >= 2 && (!best || (int32_t)(t.last - _tex[best].last) < 0)) best = i;
	}
	if (!best) return false;
	PvrHalKosTex &t = _tex[best];
	pvr_mem_free(t.ptr);
	_used -= pvrTexBytes(t);
	t.live = false; t.ptr = nullptr; t.evicted = true;
	_nEvict++;
	if (_curTex == best) _curBlend = _curDepth = -1;
	return true;
}

// Fourni par le rendu (GfxPVR) : libere un materiau inutilise garde en reserve (MaterialData::purgeOldestUnused) ;
// faux s'il n'y en a plus. Essaye avant d'evincer le decor.
// Diagnostic du blocage du PVR (logs 002 a 005, Melee, menu Start) : apres un rendu non termine, l'image suivante
// est decrite au journal en-tete par en-tete (texture, format, taille, melange, profondeur) avec l'etendue de ses
// sommets 2D (x, y, z ; valeurs non finies ou demesurees comptees). Deux images au plus.
namespace {
struct DcHdrDump { uint32_t tex, ptr, fmt; int w, h, blend, depth, view, n, bad; float x0, x1, y0, y1, z0, z1; };
DcHdrDump g_dcDump[96];
int g_dcDumpN = 0, g_dcDumpLeft = 0;
bool g_dcDumping = false;
void dcDumpPrint() {
	fprintf(stderr, "PVR IMAGE BLOQUANTE : %d en-tetes\n", g_dcDumpN);
	for (int i = 0; i < g_dcDumpN; i++) {
		const DcHdrDump &d = g_dcDump[i];
		fprintf(stderr, "PVR HDR %2d tex %u @%08x fmt %08x %dx%d vue %d mel %d prof %d | %d sommets (%d aberrants) x %.0f..%.0f y %.0f..%.0f z %g..%g\n",
			i, (unsigned)d.tex, (unsigned)d.ptr, (unsigned)d.fmt, d.w, d.h, d.view, d.blend, d.depth, d.n, d.bad,
			d.x0, d.x1, d.y0, d.y1, d.z0, d.z1);
	}
}
}

// Evenements du PVR (log 006 : SB_ISTERR toujours lu a 0, car le gestionnaire d'interruptions de KOS acquitte tous
// les drapeaux en attente, erreurs comprises, a chaque interruption ASIC). On s'intercale devant le gestionnaire de
// KOS (pvr_int_handler, rappele ensuite) : fin de liste du TA (occupation du tampon de sommets et des blocs de
// debordement de la liste d'objets a cet instant), fin de rendu, et erreurs du TA/ISP comptees.
extern "C" void pvr_int_handler(uint32_t code, void *data); // KOS, pvr_irq.c
namespace {
volatile uint32_t g_pvrErr[6]; // 0x200 ISP hors memoire, 0x201 arret de bande, 0x202 parametres pleins, 0x203 OPB plein, 0x204 entree TA illegale, 0x205 FIFO TA
volatile uint32_t g_pvrTrDone = 0, g_pvrRnDone = 0;
volatile uint32_t g_pvrVbLast = 0, g_pvrVbMax = 0, g_pvrVbCap = 0, g_pvrObLast = 0, g_pvrObMax = 0, g_pvrObCap = 0;
#ifdef ASIC_EVT_PVR_RENDERDONE_TSP
const uint16_t kEvtRenderDone = ASIC_EVT_PVR_RENDERDONE_TSP;
#else
const uint16_t kEvtRenderDone = ASIC_EVT_PVR_RENDERDONE;
#endif
void dcPvrEvt(uint32_t code, void *data) {
	if (code == ASIC_EVT_PVR_TRANSDONE) {
		// lu avant pvr_int_handler, qui peut lancer le rendu et preparer le TA pour l'image suivante
		const uint32_t vs = PVR_GET(PVR_TA_VERTBUF_START), vp = PVR_GET(PVR_TA_VERTBUF_POS), ve = PVR_GET(PVR_TA_VERTBUF_END);
		const uint32_t oi = PVR_GET(PVR_TA_OPB_INIT), op = PVR_GET(PVR_TA_OPB_POS) * 4, oe = PVR_GET(PVR_TA_OPB_END);
		g_pvrVbLast = vp > vs ? vp - vs : 0; g_pvrVbCap = ve > vs ? ve - vs : 0;
		g_pvrObLast = op > oi ? op - oi : 0; g_pvrObCap = oe > oi ? oe - oi : 0;
		if (g_pvrVbLast > g_pvrVbMax) g_pvrVbMax = g_pvrVbLast;
		if (g_pvrObLast > g_pvrObMax) g_pvrObMax = g_pvrObLast;
		g_pvrTrDone = g_pvrTrDone + 1;
	} else if (code == kEvtRenderDone) g_pvrRnDone = g_pvrRnDone + 1;
	else if (code >= 0x200 && code <= 0x205) g_pvrErr[code - 0x200] = g_pvrErr[code - 0x200] + 1;
	pvr_int_handler(code, data);
}
void dcPvrHookEvents() {
	asic_evt_set_handler(ASIC_EVT_PVR_TRANSDONE, dcPvrEvt, nullptr);
	asic_evt_set_handler(kEvtRenderDone, dcPvrEvt, nullptr);
	for (uint16_t c = 0x200; c <= 0x205; c++) { asic_evt_set_handler(c, dcPvrEvt, nullptr); asic_evt_enable(c, ASIC_IRQ_DEFAULT); }
}
}

bool (*g_pvrVramPurge)() = nullptr;
// Fourni par le rendu (video-mem) : rend l'anneau video s'il n'est plus dessine ; faux sinon.
bool (*g_pvrVideoRelease)() = nullptr;
extern uint32_t g_emiLuaMs, g_emiCtlMs; // grim.cpp (patch frametime) ; meme taille que uint32 de ScummVM
extern uint32_t g_emiActMs, g_emiActSlowMs, g_emiSndMs, g_emiFrameOpens; // grim.cpp (patch frametime2)
extern char g_emiActSlowName[24];
void dc_prof_slow(uint64_t t0, uint64_t t1, const char *why); // dc/emi/dc_prof.cpp

// Journal du 30/11 (Lucre, luc_scents / luc_law) : chaque essai refuse par KOS (VRAM morcelee, place totale suffisante)
// ecrit « out of PVR memory; texture heap probably corrupted » alors que l'allocation reussit ensuite (purge de
// materiaux inutilises ou eviction du decor) : 17 lignes trompeuses, aucune « allocation refusee ». Le message de KOS
// est masque le temps de l'essai ; les essais refuses sont comptes (bilan PVR toutes les 10 s) et un vrai echec reste
// signale par « PVR allocation de ... refusee ».
static void *tryMalloc(size_t bytes, uint32_t &fails) {
	const int lv = dbglog_level;
	dbglog_level = DBG_CRITICAL;
	void *p = pvr_mem_malloc(bytes);
	dbglog_level = lv;
	if (!p) fails++;
	return p;
}

void *PvrHalKos::allocVram(size_t bytes, bool canEvict) {
	uint32_t fails = 0;
	void *p = allocVramTry(bytes, canEvict, fails);
	if (fails && p) { _nFragAlloc++; _nFragTries += fails; }
	return p;
}

void *PvrHalKos::allocVramTry(size_t bytes, bool canEvict, uint32_t &fails) {
	for (int tries = 0; pvr_mem_available() < bytes + 4096 && g_pvrVramPurge && tries < 256 && g_pvrVramPurge(); tries++) {}
	// Sans eviction (videos) : on ne prend que la VRAM libre, sans sacrifier le decor (non recharge ensuite).
	if (!canEvict) {
		if (pvr_mem_available() < bytes + 4096) return nullptr;
		// VRAM assez grande au total mais morcelee (journal intro_b : « out of PVR memory », anneau video de 2) :
		// on libere des materiaux inutilises (jamais le decor) par lots de 8 et on reessaie, 2 fois au plus (chaque
		// echec fait ecrire « out of PVR memory » par KOS : 18 lignes au journal suivant avec un essai par materiau).
		void *p = tryMalloc(bytes, fails);
		for (int round = 0; !p && g_pvrVramPurge && round < 2; round++) {
			int freed = 0;
			while (freed < 8 && g_pvrVramPurge()) freed++;
			if (!freed) break;
			p = tryMalloc(bytes, fails);
		}
		return p;
	}
	// Anneau d'une video terminee encore en VRAM (decor charge avant la fin d'image sans video) : rendu avant tout
	if (pvr_mem_available() < bytes + 4096 && g_pvrVideoRelease) g_pvrVideoRelease();
	// Evince d'abord si la VRAM libre totale est insuffisante (evite les "out of PVR memory" de KOS).
	for (int tries = 0; pvr_mem_available() < bytes + 4096 && tries < 64 && evictOne(); tries++) {}
	void *p = tryMalloc(bytes, fails);
	// VRAM morcelee par l'anneau d'une video terminee : rendu avant les essais materiau par materiau (journal du
	// 23/11 : une quinzaine de « out of PVR memory » de KOS avant qu'il ne soit rendu)
	if (!p && g_pvrVideoRelease && g_pvrVideoRelease())
		p = tryMalloc(bytes, fails);
	// VRAM morcelee : materiaux inutilises liberes par lots de 8 avant chaque nouvel essai (log 024 : capture de 1 Mo
	// pour la vignette, 27 « out of PVR memory » de KOS avec un essai par materiau libere)
	for (int round = 0; !p && g_pvrVramPurge && round < 32; round++) {
		int freed = 0;
		while (freed < 8 && g_pvrVramPurge()) freed++;
		if (!freed) break;
		p = tryMalloc(bytes, fails);
	}
	for (int tries = 0; !p && tries < 64 && evictOne(); tries++)
		p = tryMalloc(bytes, fails);
	if (!p) {
		static int nfail = 0;
		if (nfail++ < 20) fprintf(stderr, "PVR allocation de %u Ko refusee : textures vivantes %u Ko, VRAM libre %u Ko (%u evictions)\n", (unsigned)(bytes / 1024), (unsigned)(_used / 1024), (unsigned)(pvr_mem_available() / 1024), (unsigned)_nEvict);
	}
	return p;
}

uint32_t PvrHalKos::addTex(const PvrHalKosTex &t0) {
	PvrHalKosTex t = t0;
	t.last = _frame;
	t.gen = ++_genNext ? _genNext : ++_genNext;
	_used += pvrTexBytes(t);
	_nCreate++;
	if (!_free.empty()) { uint32_t id = _free.back(); _free.pop_back(); _tex[id] = t; return id; }
	_tex.push_back(t);
	return (uint32_t)_tex.size() - 1;
}

uint32_t PvrHalKos::texCreate(int w, int h, PvrTex::Fmt fmt, const uint16_t *twiddled) {
	if (w < 8 || h < 8 || w > 1024 || h > 1024 || (w & (w - 1)) || (h & (h - 1))) { // taille impossible pour le PVR
		static int n = 0;
		if (n++ < 10) fprintf(stderr, "PVR texture %dx%d refusee (cote de 8 a 1024, puissance de 2)\n", w, h);
		return 0;
	}
	const size_t bytes = PvrTex::bytes(w, h);
	void *p = allocVram(bytes);
	if (!p) return 0;
	DC_CRUMB(4, 7);
	{ PvrBusLock bl; pvr_txr_load(twiddled, p, bytes); }
	DC_CRUMB(4, 0); // donnees deja twiddled : copie brute
	PvrHalKosTex t = {p, w, h, kosFmt(fmt) | PVR_TXRFMT_TWIDDLED, true};
	return addTex(t);
}

// Patch animvq : texture VQ precalculee (dictionnaire 2 Ko + indices twiddled), copiee telle quelle. Rectangulaire :
// indices ranges comme l'adresse twiddled du texel / 4 (carres de cote min(w,h) mis bout a bout, comme en 16 bits).
uint32_t PvrHalKos::texCreateVq(int w, int h, PvrTex::Fmt fmt, const void *data, size_t bytes) {
	if (w < 8 || h < 8 || w > 1024 || h > 1024 || (w & (w - 1)) || (h & (h - 1)) || bytes != 2048 + (size_t)w * h / 4
		|| (bytes & 31) || ((uintptr_t)data & 31))
		return 0;
	void *p = allocVram(bytes);
	if (!p) return 0;
	DC_CRUMB(4, 7);
	{ PvrBusLock bl; pvr_txr_load(data, p, bytes); }
	DC_CRUMB(4, 0);
	PvrHalKosTex t = {p, w, h, kosFmt(fmt) | PVR_TXRFMT_TWIDDLED | PVR_TXRFMT_VQ_ENABLE, true};
	t.sz = (uint32_t)bytes;
	t.cat = kCatAnim;
	return addTex(t);
}

// Patch vramstat : VRAM des textures par categorie (Ko, nombre), capture, libre. Les tuiles du decor evincees ne
// comptent plus (rendues a KOS) ; "evictables" : ce que l'eviction peut encore rendre.
void PvrHalKos::reportVram() {
	static const char *const kName[kCatCount] = {"autres", "decor", "modeles", "animees", "textes", "lineaires (video, OSD)"};
	size_t sz[kCatCount] = {0}, ev = 0;
	unsigned n[kCatCount] = {0};
	for (size_t i = 1; i < _tex.size(); i++) {
		const PvrHalKosTex &t = _tex[i];
		if (!t.live || t.view) continue;
		const int c = t.cat < kCatCount ? t.cat : kCatOther;
		sz[c] += pvrTexBytes(t);
		n[c]++;
		if (t.evictable) ev += pvrTexBytes(t);
	}
	char buf[320];
	int o = snprintf(buf, sizeof buf, "PVR VRAM par categorie :");
	for (int c = 1; c <= kCatCount; c++) {
		const int k = c % kCatCount; // "autres" en dernier
		if (n[k] && o < (int)sizeof buf)
			o += snprintf(buf + o, sizeof buf - o, " %s %u Ko (%u),", kName[k], (unsigned)(sz[k] / 1024), n[k]);
	}
	if (o < (int)sizeof buf)
		snprintf(buf + o, sizeof buf - o, " capture %u Ko ; evictables %u Ko, libre %u Ko",
			_cap ? (unsigned)(capBytes() / 1024) : 0u, (unsigned)(ev / 1024), (unsigned)(pvr_mem_available() / 1024));
	fprintf(stderr, "%s\n", buf);
	if (_nFragAlloc)
		fprintf(stderr, "PVR VRAM morcelee : %u allocations obtenues apres %u essais refuses par KOS (depuis le debut, "
			"messages « out of PVR memory » de KOS masques), %u evictions du decor\n",
			(unsigned)_nFragAlloc, (unsigned)_nFragTries, (unsigned)_nEvict);
}

// Log 009 (menu des options au bar, tas morcele) : le tampon twiddle de la taille de la texture (64 Ko pour une ligne
// 512x64) etait refuse -> lignes du menu absentes. Ecriture twiddlee directe en VRAM (mots de 32 bits), sans tampon.
uint32_t PvrHalKos::texCreateFromLinear(int w, int h, PvrTex::Fmt fmt, const uint16_t *src, int sw, int sh) {
	if (w < 8 || h < 8 || w > 1024 || h > 1024 || (w & (w - 1)) || (h & (h - 1))) return PvrHal::texCreateFromLinear(w, h, fmt, src, sw, sh);
	void *p = allocVram(PvrTex::bytes(w, h));
	if (!p) return 0;
	DC_CRUMB(4, 7);
	{
		PvrBusLock bl;
		uint32_t col[1024], row[1024];
		PvrTex::twiddleTables(col, row, w, h);
		// Ecritures 32 bits seulement : une ecriture 16 bits dans la VRAM des textures (bus 64 bits) bloque la console
		// (ecran noir a l'ouverture des options, 1re version). En twiddle, (x, y) et (x, y+1) (y pair) sont voisins :
		// une paire de pixels par mot, comme pvr_txr_load_ex de KOS.
		volatile uint32_t *d = (volatile uint32_t *)p;
		for (int y = 0; y < h; y += 2) {
			const uint32_t ry = row[y];
			const uint16_t *r0 = y < sh ? src + (size_t)y * sw : nullptr;
			const uint16_t *r1 = y + 1 < sh ? src + (size_t)(y + 1) * sw : nullptr;
			for (int x = 0; x < w; x++) {
				const uint32_t a = (r0 && x < sw) ? r0[x] : 0, b = (r1 && x < sw) ? r1[x] : 0;
				d[(col[x] + ry) >> 1] = a | (b << 16);
			}
		}
	}
	DC_CRUMB(4, 0);
	PvrHalKosTex t = {p, w, h, kosFmt(fmt) | PVR_TXRFMT_TWIDDLED, true};
	return addTex(t);
}

// Lignes fournies par l'appelant, deux a la fois (paires de texels voisins en twiddle : ecritures 32 bits)
uint32_t PvrHalKos::texCreateFromRows(int w, int h, PvrTex::Fmt fmt, void (*row)(void *ctx, int y, uint16_t *out), void *ctx) {
	if (w < 8 || h < 8 || w > 1024 || h > 1024 || (w & (w - 1)) || (h & (h - 1))) return PvrHal::texCreateFromRows(w, h, fmt, row, ctx);
	void *p = allocVram(PvrTex::bytes(w, h));
	if (!p) return 0;
	static uint32_t col[1024], rowT[1024]; // fil principal seulement : hors pile
	static uint16_t r0[1024], r1[1024];
	PvrTex::twiddleTables(col, rowT, w, h);
	volatile uint32_t *d = (volatile uint32_t *)p;
	for (int y = 0; y < h; y += 2) {
		row(ctx, y, r0);
		row(ctx, y + 1, r1);
		const uint32_t ry = rowT[y];
		PvrBusLock bl;
		DC_CRUMB(4, 7);
		for (int x = 0; x < w; x++)
			d[(col[x] + ry) >> 1] = (uint32_t)r0[x] | ((uint32_t)r1[x] << 16);
	}
	DC_CRUMB(4, 0);
	PvrHalKosTex t = {p, w, h, kosFmt(fmt) | PVR_TXRFMT_TWIDDLED, true};
	return addTex(t);
}

uint32_t PvrHalKos::texCreateLinear(int w, int h) {
	void *p = allocVram(PvrTex::bytes(w, h));
	if (!p) return 0;
	PvrHalKosTex t = {p, w, h, PVR_TXRFMT_RGB565 | PVR_TXRFMT_NONTWIDDLED, true};
	t.cat = kCatLinear;
	fprintf(stderr, "PVR texture video %dx%d\n", w, h);
	return addTex(t);
}

void PvrHalKos::texUploadLinear(uint32_t id, const uint16_t *src, int w, int h, int srcPitchBytes) {
	if (!texUsable(id)) return;
	const PvrHalKosTex &t = _tex[id];
	if (w > t.w) w = t.w;
	if (h > t.h) h = t.h;
	PvrBusLock bl;
	DC_CRUMB(4, 7);
	// Ecritures 32 bits uniquement (la VRAM n'accepte pas les ecritures 8 bits)
	for (int y = 0; y < h; y++) {
		volatile uint32_t *d = (volatile uint32_t *)((uint8_t *)t.ptr + (size_t)y * t.w * 2);
		const uint16_t *r = (const uint16_t *)((const uint8_t *)src + (size_t)y * srcPitchBytes);
		int x = 0;
		if ((((uintptr_t)r) & 3) == 0) {
			const uint32_t *r32 = (const uint32_t *)r;
			for (; x + 1 < w; x += 2) *d++ = *r32++;
		} else {
			for (; x + 1 < w; x += 2) *d++ = (uint32_t)r[x] | ((uint32_t)r[x + 1] << 16);
		}
		if (x < w) *d = r[x];
	}
	DC_CRUMB(4, 0);
}

void PvrHalKos::texDestroy(uint32_t id) {
	if (!id || id >= _tex.size()) return;
	if (_tex[id].live && _tex[id].view) {
		_tex[id].live = false; _tex[id].view = false; _tex[id].ptr = nullptr;
		_nDestroy++;
		_free.push_back(id);
		if (_capViews > 0) _capViews--;
		if (_curTex == id) _curBlend = _curDepth = -1;
		return;
	}
	if (!_tex[id].live) { // evincee de la VRAM : on recycle seulement maintenant l'identifiant
		if (_tex[id].evicted) { _tex[id].evicted = false; _nDestroy++; _free.push_back(id); }
		return;
	}
	pvr_mem_free(_tex[id].ptr);
	_used -= pvrTexBytes(_tex[id]);
	_nDestroy++;
	_tex[id].live = false; _tex[id].ptr = nullptr;
	_free.push_back(id);
	if (_curTex == id) _curBlend = _curDepth = -1; // force un nouvel en-tete
}

void PvrHalKos::setClearColor(float r, float g, float b) { pvr_set_bg_color(r, g, b); }

void PvrHalKos::beginFrame() {
	yuvSync();
	if (_inFrame) return;
	static int nb = 0; if (nb < 4) { fprintf(stderr, "PVR beginFrame %d\n", nb); nb++; }
	_frame++;
	_inFrame = true;
	_sceneOpen = false; // la scene n'est ouverte qu'au premier dessin (ensureScene)
	_recN[_recCur] = 0;
	_sent = 0;
	_recOk[_recCur] = _rec[_recCur] != nullptr;
}

void PvrHalKos::ensureScene() {
	if (_sceneOpen || g_pvrHold) return;
	yuvSync();
	// Surface de capture devenue inutile (plus aucune vue) : on rend sa VRAM.
	if (_cap && _capViews == 0) { pvr_mem_free(_cap); _cap = nullptr; _used -= capBytes(); }
	const uint64_t t0 = timer_ms_gettime64();
	if (_stLastEnd) _stEngine += t0 - _stLastEnd; // temps hors rendu (Lua, chargements, scripts...)
	if (_stLastEnd) _pmuEng += *(volatile uint32_t *)0xff100010u - _pmuLast;
	// Cadence reguliere (setPace, inventaire ouvert) : la scene ne commence pas avant _pace trames d'affichage depuis
	// le debut de la precedente. Inventaire a ~20 ms par image (log 030 : 46-50 i/s) : sans elle, chaque image
	// restait affichee 1 ou 2 trames selon l'instant ou son rendu finissait (16,7 / 33,3 ms melangees, objet qui
	// tourne par a-coups : sa rotation suit le temps du moteur, pas celui de l'affichage) ; avec, 2 trames pour
	// toutes. Attente bornee a 100 ms.
	// 19/12 (journaux 025 / 026 : combat contre LeChuck et generique a 33-42 i/s, 1 et 2 trames melangees : a-coups) :
	// cadence automatique. Travail d'une image (moteur + rendu + attente du PVR, sans l'attente de cadence) mesure sur
	// des fenetres de 30 images : 30 % ou plus au-dela de 16 ms -> 2 trames par image (30 i/s reguliers) ; ensuite
	// 90 % ou plus sous 13 ms -> cadence libre (60 i/s). La cadence demandee (inventaire) reste prioritaire.
	{
		const uint64_t nowUs = timer_us_gettime64();
		if (_busyUs0) {
			const uint64_t busy = nowUs - _busyUs0;
			_apN++;
			if (busy > 16000) _apSlow++;
			if (busy < 13000) _apFast++;
			if (_apN >= 30) {
				const unsigned prev = _autoPace;
				if (!_autoPace && _apSlow * 10 >= _apN * 3) _autoPace = 2;
				else if (_autoPace && _apFast * 10 >= _apN * 9) _autoPace = 0;
				if (prev != _autoPace) {
					if (_autoPace) _apOn++; else _apOff++;
					static unsigned nlog = 0;
					if (++nlog <= 30)
						fprintf(stderr, "PVR cadence automatique %s (%u images sur %u au-dela de 16 ms, %u sous 13 ms)\n",
						        _autoPace ? "reguliere : 2 trames par image" : "libre", (unsigned)_apSlow, (unsigned)_apN, (unsigned)_apFast);
				}
				_apN = _apSlow = _apFast = 0;
			}
		}
	}
	{
		pvr_stats_t st;
		const unsigned pace = _pace > _autoPace ? _pace : _autoPace;
		if (_autoPace) _apFrames++;
		if (pace > 1 && pvr_get_stats(&st) == 0 && (uint32_t)st.vbl_count - _paceVbl < pace) {
			const uint64_t w0 = timer_ms_gettime64();
			for (int i = 0; i < 100 && pvr_get_stats(&st) == 0 && (uint32_t)st.vbl_count - _paceVbl < pace; i++)
				thd_sleep(1);
			_paceWaits++;
			_paceMs += (uint32_t)(timer_ms_gettime64() - w0);
		}
		if (pvr_get_stats(&st) == 0) {
			const uint32_t dv = (uint32_t)st.vbl_count - _paceVbl;
			_vblHist[dv < 4 ? dv : 4]++;
			_paceVbl = (uint32_t)st.vbl_count;
		}
		_busyUs0 = timer_us_gettime64();
	}
	if (g_dcCrumbOn) dc_crumb_redraw();
	DC_CRUMB(0, 1);
	pvr_wait_ready();
	const uint64_t t1 = timer_ms_gettime64();
	// Rendu precedent jamais termine (attente de 100 ms expiree) : etat d'erreur du TA/ISP (SB_ISTERR) au journal,
	// puis effacement des drapeaux. Bits : 0 ISP hors cache, 1 debordement Z, 2 parametres ISP/TSP pleins (tampon
	// de sommets), 3 liste d'objets pleine (OPB), 4 parametre illegal du TA, 5 FIFO du TA, ...
	static uint32_t s_prevV = 0, s_prevH = 0;
	const uint32_t frameV = _stVerts >= s_prevV ? _stVerts - s_prevV : _stVerts;
	const uint32_t frameH = _stHdr >= s_prevH ? _stHdr - s_prevH : _stHdr;
	s_prevV = _stVerts; s_prevH = _stHdr;
	static uint32_t s_rnPrev = 0; // fins de rendu vues a l'image precedente
	if (t1 - t0 >= 90) {
		volatile uint32_t *const isterr = (volatile uint32_t *)0xa05f6908u;
		const uint32_t e = *isterr;
		static int nlog = 0;
		static uint32_t s_tr = 0, s_rn = 0;
		if (nlog < 12) {
			nlog++;
			fprintf(stderr, "PVR rendu non termine (%u ms) : SB_ISTERR %08x, image precedente %u sommets, %u en-tetes, %u Ko de textures\n",
				(unsigned)(t1 - t0), (unsigned)e, (unsigned)frameV, (unsigned)frameH, (unsigned)(_used / 1024));
			fprintf(stderr, "PVR   depuis le precedent : %u fins de liste TA, %u fins de rendu ; erreurs (total) ISP %u bande %u param %u OPB %u entreeTA %u fifo %u ;"
				" derniere liste : sommets %u/%u Ko, debordement OPB %u/%u Ko ; registres sommets %08x..%08x/%08x OPB %08x init %08x fin %08x\n",
				(unsigned)(g_pvrTrDone - s_tr), (unsigned)(g_pvrRnDone - s_rn),
				(unsigned)g_pvrErr[0], (unsigned)g_pvrErr[1], (unsigned)g_pvrErr[2], (unsigned)g_pvrErr[3], (unsigned)g_pvrErr[4], (unsigned)g_pvrErr[5],
				(unsigned)(g_pvrVbLast / 1024), (unsigned)(g_pvrVbCap / 1024), (unsigned)(g_pvrObLast / 1024), (unsigned)(g_pvrObCap / 1024),
				(unsigned)PVR_GET(PVR_TA_VERTBUF_START), (unsigned)PVR_GET(PVR_TA_VERTBUF_POS), (unsigned)PVR_GET(PVR_TA_VERTBUF_END),
				(unsigned)(PVR_GET(PVR_TA_OPB_POS) * 4), (unsigned)PVR_GET(PVR_TA_OPB_INIT), (unsigned)PVR_GET(PVR_TA_OPB_END));
		}
		s_tr = g_pvrTrDone; s_rn = g_pvrRnDone;
		// Rendu bloque (aucune fin de rendu depuis l'image precedente, deja attendue elle aussi) : sans rien faire,
		// KOS attend cette fin pour toujours (jeu fige, log 007). On reinitialise l'ISP/TSP et on simule la fin de
		// rendu aupres de KOS : il affiche l'image (incomplete), lance le rendu en attente et repart.
		if (g_pvrRnDone == s_rnPrev) {
			static unsigned nreset = 0;
			PVR_SET(PVR_RESET, PVR_RESET_ISPTSP);
			PVR_SET(PVR_RESET, PVR_RESET_NONE);
			const int fl = irq_disable();
			pvr_int_handler(kEvtRenderDone, nullptr);
			irq_restore(fl);
			if (++nreset <= 20) fprintf(stderr, "PVR rendu bloque : ISP/TSP reinitialise, fin de rendu simulee (%u)\n", nreset);
		}
		if (e) *isterr = e;
		if (!g_dcDumping && g_dcDumpLeft == 0 && nlog <= 2) g_dcDumpLeft = 1; // decrire l'image qui commence
	}
	s_rnPrev = g_pvrRnDone;
	if (g_dcDumping) { dcDumpPrint(); g_dcDumping = false; }
	if (g_dcDumpLeft > 0) { g_dcDumpLeft = 0; g_dcDumping = true; g_dcDumpN = 0; }
	_pmuStart = *(volatile uint32_t *)0xff100010u;
	g_dcInRender = 1; // profileur : echantillons du rendu (lignes PROFENG = hors rendu)
	_stWait += t1 - t0;
	_stFrameStart = t1;
	pvr_scene_begin();
	DC_CRUMB(0, 2);
	pvr_list_begin(PVR_LIST_TR_POLY);
	_sceneOpen = true;
	_curBlend = _curDepth = -1; _curTex = 0xffffffffu; _curView = nullptr;
}

void *PvrHalKos::recSlot() {
	uint8_t *r = _rec[_recCur];
	// mode direct : tampon plein -> tout est deja parti ou part maintenant, on repart du debut
	if (_direct && _sceneOpen && _recOk[_recCur] && _recN[_recCur] >= _recCap) { flushPrims(); _recN[_recCur] = _sent = 0; }
	// enregistrement plein : la suite de l'image part directement ; le debut (decor d'abord) reste rejouable
	if (!_recOk[_recCur] || _recN[_recCur] >= _recCap) return nullptr;
	return r + (size_t)(_recN[_recCur]++) * 32;
}

void PvrHalKos::flushPrims() {
	yuvSync();
	if (!_sceneOpen) return; // hors liste ouverte (entre deux images) : rien en attente pour cette image
	const uint32_t n = _recN[_recCur];
	if (n > _sent) {
		pvr_prim(_rec[_recCur] + (size_t)_sent * 32, (size_t)(n - _sent) * 32);
		_sent = n;
	}
}

void PvrHalKos::prim32(const void *d) {
	void *slot = recSlot();
	if (slot) {
		// copie en ligne (8 mots) : memcpy de 32 octets restait un appel de fonction, des milliers par image
		// (profil du log 030 : un des premiers appelants de memcpy)
		typedef uint32_t __attribute__((may_alias)) U32A;
		const U32A *s = (const U32A *)d;
		U32A *o = (U32A *)slot;
		shz_dcache_alloc_line(slot);
		const uint32_t a0 = s[0], a1 = s[1], a2 = s[2], a3 = s[3], a4 = s[4], a5 = s[5], a6 = s[6], a7 = s[7];
		o[0] = a0; o[1] = a1; o[2] = a2; o[3] = a3; o[4] = a4; o[5] = a5; o[6] = a6; o[7] = a7;
		afterSlot();
	}
	else { flushPrims(); if (!g_pvrHold) pvr_prim(d, 32); }
}

void PvrHalKos::endFrame() {
	g_dcBeatGame = g_dcBeatGame + 1;
	yuvSync();
	if (!_inFrame) return;
	if (g_pvrHold) {
		dcPvrTraceFrame("jetee (PVR tenu par la video)", 0, 0);
		// PVR tenu par la video : image jetee ; le moteur (scripts seulement) ralentit pour laisser le processeur
		// au decodage (~20 images/s : assez pour les scripts cales sur l'heure de la video)
		_inFrame = false;
		_recN[_recCur] = 0;
		_sent = 0;
		s_prevEnd = 0; // pas d'IMAGE LENTE de toute la duree de la video a la premiere image suivante
		thd_sleep(45);
		_stLastEnd = timer_ms_gettime64();
		return;
	}
	static int ne = 0; if (ne < 4) { fprintf(stderr, "PVR endFrame %d\n", ne); ne++; }
	const bool hadScene = _sceneOpen;
	const uint64_t tw0 = _stWait;
	const uint32_t tv0 = _stVerts;
	ensureScene();
	flushPrims();
	DC_CRUMB(0, 3);
	pvr_list_finish();
	pvr_scene_finish();
	DC_CRUMB(0, 4);
	_inFrame = false;
	_sceneOpen = false;
	_recCur ^= 1; // l'image terminee devient "la precedente" (rejouable pour une capture)
	if (s_traceLeft > 0)
		dcPvrTraceFrame(hadScene ? "dessinee" : "vide (rien dessine)", (uint32_t)(_stWait - tw0), _stVerts - tv0);
	const uint64_t t = timer_ms_gettime64();
	_stSubmit += t - _stFrameStart;
	_pmuLast = *(volatile uint32_t *)0xff100010u;
	_pmuRen += _pmuLast - _pmuStart;
	g_dcInRender = 0;
	{
		// images lentes (animations qui sautent) : duree depuis la fin de l'image precedente et part du moteur
		uint64_t &prevEnd = s_prevEnd;
		static unsigned nSlow = 0;
		if (prevEnd && t - prevEnd >= 150 && nSlow < 300) {
			nSlow++;
			fprintf(stderr, "IMAGE LENTE %u ms (moteur %u ms dont scripts %u ms, touches %u ms, acteurs %u ms [%s %u ms], son %u ms, "
				"%u fichiers ouverts ; rendu %u ms)\n", (unsigned)(t - prevEnd),
				(unsigned)(_stFrameStart - (_stLastEnd ? _stLastEnd : _stFrameStart)), (unsigned)g_emiLuaMs, (unsigned)g_emiCtlMs,
				(unsigned)g_emiActMs, g_emiActSlowName, (unsigned)g_emiActSlowMs, (unsigned)g_emiSndMs, (unsigned)g_emiFrameOpens,
				(unsigned)(t - _stFrameStart));
			// a-coups des scripts ou des touches : echantillons du profileur pendant l'image (lignes PROFSLOW)
			// seuil des scripts 150 -> 80 ms (06/12, journal 034 : images de 90-140 ms de scripts au debut des repliques
			// du Lua Bar, sans echantillons)
			if (g_emiLuaMs >= 80 || g_emiCtlMs >= 20)
				dc_prof_slow(prevEnd, t, g_emiLuaMs >= 80 ? "scripts" : "touches");
		}
		// jauges de performance a l'ecran (dc_console.cpp, option du menu)
		if (prevEnd && dc_perf_frame)
			dc_perf_frame((unsigned)(t - prevEnd), (unsigned)(_stFrameStart - (_stLastEnd ? _stLastEnd : _stFrameStart)),
				(unsigned)(t - _stFrameStart), (unsigned)g_emiLuaMs, (unsigned)g_emiActMs);
		// grim.cpp (patches frametime, frametime2) : temps de l'image par partie du moteur
		g_emiLuaMs = g_emiCtlMs = g_emiActMs = g_emiActSlowMs = g_emiSndMs = g_emiFrameOpens = 0;
		g_emiActSlowName[0] = 0;
		prevEnd = t;
	}
	_stLastEnd = t;
	if (!_stT0) _stT0 = t;
	_stFrames++;
#ifdef EMI_QUIET
	if (false) {
#else
	if (t - _stT0 >= 10000) {
#endif
		const unsigned ms = (unsigned)(t - _stT0);
		fprintf(stderr, "PVRSTAT %u img en %u ms = %.1f fps | moteur %u ms, soumission %u ms, attente PVR %u ms | quads %u tris %u sommets %u en-tetes %u (par image) | VRAM tex %u Ko | appels: bitmap %u (sans texc %u) acteurs %u faces %u textes %u cree-tex %u video %u sprites %u\n",
		        _stFrames, ms, _stFrames * 1000.0 / ms, (unsigned)_stEngine / _stFrames, (unsigned)_stSubmit / _stFrames, (unsigned)_stWait / _stFrames,
		        _stQuads / _stFrames, _stTris / _stFrames, _stVerts / _stFrames, _stHdr / _stFrames, (unsigned)(_used / 1024), emi_gfx_cnt[0], emi_gfx_cnt[1], emi_gfx_cnt[2], emi_gfx_cnt[3], emi_gfx_cnt[4], emi_gfx_cnt[5], emi_gfx_cnt[6], emi_gfx_cnt[7]);
		fprintf(stderr, "PVR tampons du TA (max sur la periode) : sommets %u/%u Ko, debordement de la liste d'objets %u/%u Ko ; erreurs (total) ISP %u bande %u param %u OPB %u entreeTA %u fifo %u\n",
			(unsigned)(g_pvrVbMax / 1024), (unsigned)(g_pvrVbCap / 1024), (unsigned)(g_pvrObMax / 1024), (unsigned)(g_pvrObCap / 1024),
			(unsigned)g_pvrErr[0], (unsigned)g_pvrErr[1], (unsigned)g_pvrErr[2], (unsigned)g_pvrErr[3], (unsigned)g_pvrErr[4], (unsigned)g_pvrErr[5]);
		g_pvrVbMax = g_pvrObMax = 0;
		// regularite de l'affichage : une image qui garde 1 trame puis la suivante 2 se voit (a-coups) meme a 45 i/s
		fprintf(stderr, "PVR trames d'affichage par image : 1 = %u, 2 = %u, 3 = %u, 4+ = %u (0 = %u) ; cadence reguliere : %u images retenues, %u ms d'attente ; cadence automatique : %u images, %u departs, %u fins\n",
			(unsigned)_vblHist[1], (unsigned)_vblHist[2], (unsigned)_vblHist[3], (unsigned)_vblHist[4], (unsigned)_vblHist[0],
			(unsigned)_paceWaits, (unsigned)_paceMs, (unsigned)_apFrames, (unsigned)_apOn, (unsigned)_apOff);
		_apFrames = _apOn = _apOff = 0;
		memset(_vblHist, 0, sizeof _vblHist);
		_paceWaits = _paceMs = 0;
		{
			extern uint32_t g_emiModelUs[3]; // modelemi.cpp (patch lightcull) : deformation, eclairage, faces (us)
			// Compteur materiel 1 du SH4 (le 0 sert a l'horloge de KOS) : un evenement par periode de 10 s, a tour de role.
			// Temps fige (cycles a 200 MHz, tous fils confondus) ou nombre de defauts par image.
			{
				struct PmuEv { uint16_t ev; bool cycles; const char *name; };
				static const PmuEv kPmu[] = {
					{0x24, true, "processeur fige par les defauts du cache d'instructions"},
					{0x25, true, "processeur fige par les defauts du cache de donnees"},
					{0x08, false, "defauts du cache d'instructions"},
					{0x04, false, "defauts de lecture du cache de donnees"},
					{0x13, false, "instructions executees"},
				};
				static int pmuCur = -1;
				extern uint32_t g_emiModelPmu[3]; // modelemi.cpp (patch pmuphase) : ecarts du compteur par phase
				volatile uint16_t *const pmcr = (volatile uint16_t *)0xff000088u; // PMCR2 (PMCR1 a 0xff000084, pas de 2 mots)
				volatile uint32_t *const hiR = (volatile uint32_t *)0xff10000cu, *const loR = (volatile uint32_t *)0xff100010u;
				if (pmuCur >= 0 && _stFrames) {
					uint32_t hi, lo, hi2;
					do { hi = *hiR; lo = *loR; hi2 = *hiR; } while (hi != hi2);
					const uint64_t c = ((uint64_t)(hi & 0xffff) << 32) | lo;
					const PmuEv &e = kPmu[pmuCur];
					if (e.cycles)
						fprintf(stderr, "PMU %s : %.1f %% du temps (%.1f ms par image)\n", e.name,
						        (double)c * 100.0 / ((double)ms * 200000.0), (double)c / 200000.0 / _stFrames);
					else
						fprintf(stderr, "PMU %s : %u par image\n", e.name, (unsigned)(c / _stFrames));
					// Repartition : moteur (Lua, acteurs, animation, son... entre deux images), rendu (scene ouverte), dont
					// modeles 3D (patch pmuphase, memes bornes que les temps plus bas) ; "autre" : attente du PVR, fils a part
					const double tot = (double)c, d = g_emiModelPmu[0], l = g_emiModelPmu[1], fc = g_emiModelPmu[2];
					const double eng = _pmuEng, ren = _pmuRen, oth = tot - eng - ren;
					const double k = e.cycles ? 1.0 / 200000.0 / _stFrames : 1.0 / _stFrames;
					fprintf(stderr, e.cycles ? "PMU   dont moteur %.1f, rendu %.1f (modeles : deformation %.1f, eclairage %.1f, faces %.1f ; "
					                           "reste du rendu %.1f), autre %.1f ms par image\n"
					                         : "PMU   dont moteur %.0f, rendu %.0f (modeles : deformation %.0f, eclairage %.0f, faces %.0f ; "
					                           "reste du rendu %.0f), autre %.0f par image\n",
					        eng * k, ren * k, d * k, l * k, fc * k, (ren - d - l - fc) * k, oth * k);
				}
				pmuCur = (pmuCur + 1) % (int)(sizeof kPmu / sizeof kPmu[0]);
				*pmcr = 0;
				*pmcr = 0x2000; // remise a zero
				*pmcr = (uint16_t)(0xc000 | kPmu[pmuCur].ev); // marche, horloge processeur
				g_emiModelPmu[0] = g_emiModelPmu[1] = g_emiModelPmu[2] = 0;
				_pmuEng = _pmuRen = 0;
				_pmuLast = *(volatile uint32_t *)0xff100010u; // compteur remis a zero : le moteur repart de la
			}
			extern uint32_t g_emiPoseUs; // modelemi.cpp (patch skinbox) : poses des squelettes, comprises dans la deformation
			if (_stFrames)
				fprintf(stderr, "PVR modeles 3D par image : deformation %.1f ms (dont poses des squelettes %.1f ms), eclairage %.1f ms, envoi des faces %.1f ms\n",
				        g_emiModelUs[0] / 1000.0 / _stFrames, g_emiPoseUs / 1000.0 / _stFrames, g_emiModelUs[1] / 1000.0 / _stFrames,
				        g_emiModelUs[2] / 1000.0 / _stFrames);
			g_emiModelUs[0] = g_emiModelUs[1] = g_emiModelUs[2] = 0;
			g_emiPoseUs = 0;
			extern uint32_t g_emiLitStat[7];   // modelemi.cpp (patches litcache, lithalf)
			extern uint32_t g_emiFaceStat[6];  // gfx_pvr.cpp
			const unsigned f = _stFrames ? _stFrames : 1;
			fprintf(stderr, "PVR eclairage par image : %u refaits, %u repris tels quels, %u differes d'une image, %u sommets, %u couples lampe-sommet ; "
			        "habillage : %u refaits, %u repris\n", (unsigned)(g_emiLitStat[0] / f), (unsigned)(g_emiLitStat[1] / f),
			        (unsigned)(g_emiLitStat[6] / f),
			        (unsigned)(g_emiLitStat[4] / f), (unsigned)(g_emiLitStat[5] / f), (unsigned)(g_emiLitStat[2] / f), (unsigned)(g_emiLitStat[3] / f));
			fprintf(stderr, "PVR faces par image : %u triangles, %u de dos, %u sommets transformes, %u envoyes, envoi au PVR %.1f ms ; "
			        "%u triangles aberrants ou traits ecartes en %u images\n",
			        (unsigned)(g_emiFaceStat[0] / f), (unsigned)(g_emiFaceStat[1] / f), (unsigned)(g_emiFaceStat[2] / f),
			        (unsigned)(g_emiFaceStat[3] / f), g_emiFaceStat[4] / 1000.0 / f, (unsigned)g_emiFaceStat[5], f);
			extern uint32_t g_emiSkelStat[2]; // skeleton.cpp (patch skellazy)
			fprintf(stderr, "PVR squelettes par image : %u animations demandees, %u poses calculees (les autres hors champ)\n",
			        (unsigned)(g_emiSkelStat[0] / f), (unsigned)(g_emiSkelStat[1] / f));
			g_emiSkelStat[0] = g_emiSkelStat[1] = 0;
			for (int i = 0; i < 7; i++) g_emiLitStat[i] = 0;
			for (int i = 0; i < 6; i++) g_emiFaceStat[i] = 0;
		}
		{
			extern uint32_t g_emiTexHalfCount, g_emiTexHalfSaved; // gfx_pvr.cpp (patch texhalf)
			if (g_emiTexHalfCount)
				fprintf(stderr, "PVR textures animees a mi-resolution : %u (%u Ko de VRAM gagnes depuis le debut)\n",
				        (unsigned)g_emiTexHalfCount, (unsigned)(g_emiTexHalfSaved / 1024));
			extern uint32_t g_emiTexVqCount, g_emiTexVqSaved, g_emiTexVqFail; // gfx_pvr.cpp (patch animvq)
			if (g_emiTexVqCount || g_emiTexVqFail)
				fprintf(stderr, "PVR textures animees en VQ : %u (%u Ko de VRAM gagnes depuis le debut sur la pleine resolution 16 bits), %u refusees\n",
				        (unsigned)g_emiTexVqCount, (unsigned)(g_emiTexVqSaved / 1024), (unsigned)g_emiTexVqFail);
			extern uint32_t g_emiTileVqCount, g_emiTileVqSaved, g_emiTileVqMismatch; // gfx_pvr.cpp (patch tilvq)
			if (g_emiTileVqCount || g_emiTileVqMismatch)
				fprintf(stderr, "PVR decor en VQ : %u tuiles chargees (%u Ko de VRAM de moins que en 16 bits, depuis le debut), %u ecartees (texels differents)\n",
				        (unsigned)g_emiTileVqCount, (unsigned)(g_emiTileVqSaved / 1024), (unsigned)g_emiTileVqMismatch);
			reportVram();
			extern uint32_t g_emiTextCacheStat[4]; // gfx_pvr.cpp : lignes reprises du cache / rendues / perdues ; refaits
			if (g_emiTextCacheStat[0] + g_emiTextCacheStat[1] + g_emiTextCacheStat[2] + g_emiTextCacheStat[3])
				fprintf(stderr, "PVR textes : %u lignes reprises du cache, %u rendues, %u textures perdues, %u textes refaits au dessin\n",
				        (unsigned)g_emiTextCacheStat[0], (unsigned)g_emiTextCacheStat[1], (unsigned)g_emiTextCacheStat[2],
				        (unsigned)g_emiTextCacheStat[3]);
			g_emiTextCacheStat[0] = g_emiTextCacheStat[1] = g_emiTextCacheStat[2] = g_emiTextCacheStat[3] = 0;
			extern uint32_t g_emiColStat[2]; // gfx_pvr.cpp (patch colcache) : faces dont les couleurs sont recalculees / reprises
			if (g_emiColStat[0] + g_emiColStat[1])
				fprintf(stderr, "PVR couleurs des sommets : %u faces recalculees, %u reprises\n", (unsigned)g_emiColStat[0],
				        (unsigned)g_emiColStat[1]);
			g_emiColStat[0] = g_emiColStat[1] = 0;
		}
		if (g_emiBinkMs[3]) {
			fprintf(stderr, "BINK %u images decodees : video %u ms/img, YUV->RGB %u ms/img, audio %u ms/img\n", (unsigned)g_emiBinkMs[3],
			        (unsigned)(g_emiBinkMs[1] / g_emiBinkMs[3]), (unsigned)(g_emiBinkMs[2] / g_emiBinkMs[3]), (unsigned)(g_emiBinkMs[0] / g_emiBinkMs[3]));
			for (int i = 0; i < 4; i++) g_emiBinkMs[i] = 0;
		}
		for (int i = 0; i < 8; i++) emi_gfx_cnt[i] = 0;
		fflush(stderr);
		_stT0 = t; _stFrames = _stQuads = _stTris = _stHdr = _stVerts = 0; _stEngine = _stSubmit = _stWait = 0;
	}
}

bool PvrHalKos::texPolyHeader(uint32_t tex, void *hdr32) {
	if (!tex || tex >= _tex.size() || !_tex[tex].live || _tex[tex].view) return false;
	const PvrHalKosTex &t = _tex[tex];
	pvr_poly_cxt_t cxt;
	pvr_poly_cxt_txr(&cxt, PVR_LIST_TR_POLY, t.fmt, t.w, t.h, t.ptr, t.nearest ? PVR_FILTER_NONE : PVR_FILTER_BILINEAR);
	cxt.txr.env = PVR_TXRENV_MODULATEALPHA;
	cxt.gen.alpha = PVR_ALPHA_ENABLE;
	cxt.blend.src = PVR_BLEND_SRCALPHA;
	cxt.blend.dst = PVR_BLEND_INVSRCALPHA;
	cxt.gen.culling = PVR_CULLING_NONE;
	cxt.depth.comparison = PVR_DEPTHCMP_ALWAYS;
	cxt.depth.write = PVR_DEPTHWRITE_DISABLE;
	pvr_poly_compile((pvr_poly_hdr_t *)hdr32, &cxt);
	_tex[tex].last = _frame;
	return true;
}

void PvrHalKos::setState(uint32_t tex, int blend, int depth) {
	if (tex && tex < _tex.size()) _tex[tex].last = _frame;
	if (blend == 1 && _additive) blend = 2; // materiau additif (GfxPVR::setBlendMode)
	if (tex == _curTex && blend == _curBlend && depth == _curDepth) return;
	pvr_poly_cxt_t cxt;
	if (tex && tex < _tex.size() && _tex[tex].live) {
		const PvrHalKosTex &t = _tex[tex];
		pvr_poly_cxt_txr(&cxt, PVR_LIST_TR_POLY, t.fmt, t.w, t.h, t.ptr, t.nearest ? PVR_FILTER_NONE : PVR_FILTER_BILINEAR);
		cxt.txr.env = PVR_TXRENV_MODULATEALPHA;
		if (t.clamp) cxt.txr.uv_clamp = PVR_UVCLAMP_UV;
	} else {
		pvr_poly_cxt_col(&cxt, PVR_LIST_TR_POLY);
	}
	if (blend) {
		cxt.gen.alpha = PVR_ALPHA_ENABLE;
		cxt.blend.src = PVR_BLEND_SRCALPHA; cxt.blend.dst = blend == 2 ? PVR_BLEND_ONE : PVR_BLEND_INVSRCALPHA;
	} else { // opaque : melange "source seule" ; alpha ignore
		cxt.gen.alpha = PVR_ALPHA_DISABLE;
		cxt.blend.src = PVR_BLEND_ONE; cxt.blend.dst = PVR_BLEND_ZERO;
		if (cxt.txr.enable == PVR_TEXTURE_ENABLE) cxt.txr.alpha = PVR_TXRALPHA_DISABLE;
	}
	cxt.gen.culling = PVR_CULLING_NONE; // culling fait en logiciel (PvrMath::isFrontFacing)
	// 0 : sans profondeur ; 1 : test + ecriture (modeles 3D) ; 2 : test seul (sprites : leurs pixels
	// transparents ne doivent pas masquer ce qui est dessine ensuite, TinyGL les ecarte par alpha test) ;
	// 3 : comme 1, faces arriere eliminees par le PVR (bandes des modeles, patch facestrips). Face avant = sens des
	// aiguilles d'une montre a l'ecran (y vers le bas : meme test que PvrMath::isFrontFacing) ; EMI_FACECULL_CW
	// inverse si le PVR compte le sens autrement.
	if (depth == 3) {
#ifdef EMI_FACECULL_CW
		cxt.gen.culling = PVR_CULLING_CW;
#else
		cxt.gen.culling = PVR_CULLING_CCW;
#endif
	}
	// 19/12 (robot singe geant : jambe droite blanche, bleue et verte au lieu de rouge) : comme ScummVM (GL_LEQUAL pour
	// EMI, gfx_opengl.cpp), une face dessinee apres une autre a la meme profondeur passe : des maillages d'EMI
	// redessinent les memes triangles, d'abord en couleurs des sommets puis textures (mec.mesh : face 0 sans texture,
	// faces 2 / 3 texturees sur les memes sommets). Avec GREATER, la premiere (couleurs) restait. 1/w : GEQUAL = LEQUAL.
	if (depth == 1 || depth == 3) { cxt.depth.comparison = PVR_DEPTHCMP_GEQUAL; cxt.depth.write = PVR_DEPTHWRITE_ENABLE; }
	else if (depth == 2) { cxt.depth.comparison = PVR_DEPTHCMP_GREATER; cxt.depth.write = PVR_DEPTHWRITE_DISABLE; }
	else                 { cxt.depth.comparison = PVR_DEPTHCMP_ALWAYS;  cxt.depth.write = PVR_DEPTHWRITE_DISABLE; }
	pvr_poly_hdr_t hdr __attribute__((aligned(32)));
	pvr_poly_compile(&hdr, &cxt);
	prim32(&hdr);
	_stHdr++;
	if (g_dcDumping && g_dcDumpN < 96) {
		DcHdrDump &d = g_dcDump[g_dcDumpN++];
		const bool tx = tex && tex < _tex.size() && _tex[tex].live;
		d.tex = tex; d.ptr = tx ? (uint32_t)(uintptr_t)_tex[tex].ptr : 0; d.fmt = tx ? (uint32_t)_tex[tex].fmt : 0;
		d.w = tx ? _tex[tex].w : 0; d.h = tx ? _tex[tex].h : 0; d.view = tx && _tex[tex].view;
		d.blend = blend; d.depth = depth; d.n = 0; d.bad = 0;
		d.x0 = d.y0 = d.z0 = 1e30f; d.x1 = d.y1 = d.z1 = -1e30f;
	}
	_curTex = tex; _curBlend = blend; _curDepth = depth;
	_curView = (tex && tex < _tex.size() && _tex[tex].view) ? &_tex[tex] : nullptr;
}

void PvrHalKos::emitV(float x, float y, float z, float u, float v, uint32_t argb, bool eol) {
	pvr_vertex_t tmp __attribute__((aligned(32)));
	pvr_vertex_t *vt = (pvr_vertex_t *)recSlot();
	const bool direct = !vt;
	if (direct) { flushPrims(); vt = &tmp; }
	else shz_dcache_alloc_line(vt); // ligne de 32 octets entierement ecrite : reservee sans lecture (MOVCA.L)
	if (_curView) { u = _curView->u0 + u * _curView->su; v = _curView->v0 + v * _curView->sv; }
	_stVerts++;
	if (g_dcDumping && g_dcDumpN > 0) {
		DcHdrDump &d = g_dcDump[g_dcDumpN - 1];
		d.n++;
		if (!(x > -1e5f && x < 1e5f && y > -1e5f && y < 1e5f && z > 0.f && z < 1e9f)) d.bad++;
		else {
			if (x < d.x0) d.x0 = x; if (x > d.x1) d.x1 = x;
			if (y < d.y0) d.y0 = y; if (y > d.y1) d.y1 = y;
			if (z < d.z0) d.z0 = z; if (z > d.z1) d.z1 = z;
		}
	}
	vt->flags = eol ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX;
	vt->x = x; vt->y = y; vt->z = z; vt->u = u; vt->v = v; vt->argb = argb; vt->oargb = 0;
	if (direct) { if (!g_pvrHold) pvr_prim(vt, 32); }
	else afterSlot();
}

void PvrHalKos::drawQuad(const PvrQuad &q) {
	if (!_inFrame) return;
	if (q.tex && !texUsable(q.tex)) return; // decor evince de la VRAM : on ne dessine rien
	_stQuads++;
	ensureScene();
	setState(q.tex, q.blend ? 1 : 0, q.useDepth ? 1 : 0);
	const float z = q.useDepth ? q.z : 1.0f; // z de 2D sans effet (profondeur toujours/sans ecriture), mais > 0
	// bande de 4 sommets : (0,0) (1,0) (0,1) (1,1)
	emitV(q.x,       q.y,       z, q.u0, q.v0, q.argb, false);
	emitV(q.x + q.w, q.y,       z, q.u1, q.v0, q.argb, false);
	emitV(q.x,       q.y + q.h, z, q.u0, q.v1, q.argb, false);
	emitV(q.x + q.w, q.y + q.h, z, q.u1, q.v1, q.argb, true);
}

void PvrHalKos::drawTri(uint32_t tex, const PvrMath::ScreenVert v[3], bool blend) {
	if (!_inFrame) return;
	if (tex && !texUsable(tex)) return;
	_stTris++;
	ensureScene();
	setState(tex, blend ? 1 : 0, 1);
	for (int i = 0; i < 3; i++)
		emitV(v[i].x, v[i].y, v[i].z, v[i].u, v[i].v, v[i].argb, i == 2);
}

void PvrHalKos::drawStrips(uint32_t tex, const PvrMath::ScreenVert *v, const uint8_t *eol, int n, bool blend) {
	if (!_inFrame || n < 3) return;
	if (tex && !texUsable(tex)) return;
	ensureScene();
	setState(tex, blend ? 1 : 0, 1);
	int len = 0;
	for (int i = 0; i < n; i++) {
		emitV(v[i].x, v[i].y, v[i].z, v[i].u, v[i].v, v[i].argb, eol[i] != 0);
		len++;
		if (eol[i]) { if (len >= 3) _stTris += len - 2; len = 0; }
	}
}

PvrRawVert *PvrHalKos::stripReserve(uint32_t tex, bool blend, int n) { return stripReserveDepth(tex, blend, n, 1); }
PvrRawVert *PvrHalKos::stripReserveCull(uint32_t tex, bool blend, int n) { return stripReserveDepth(tex, blend, n, 3); }
PvrRawVert *PvrHalKos::stripReserveDepth(uint32_t tex, bool blend, int n, int depth) {
	if (!_inFrame || n <= 0) return nullptr;
	if (tex && !texUsable(tex)) return nullptr;
	ensureScene();
	setState(tex, blend ? 1 : 0, depth);
	const int cur = _recCur;
	if (_direct && _recOk[cur] && _recN[cur] + (uint32_t)n > _recCap && (uint32_t)n <= _recCap) {
		flushPrims(); // tout le tampon part dans le TA (copie immediate par les store queues) : on repart du debut
		_recN[cur] = _sent = 0;
	}
	if (_curView || !_recOk[cur] || _recN[cur] + (uint32_t)n > _recCap) return nullptr;
	_resBase = _recN[cur];
	_recN[cur] += n;
	return (PvrRawVert *)(_rec[cur] + (size_t)_resBase * 32);
}

// Envoi direct des faces des modeles (DCA3 : pvr_dr_target / pvr_dr_commit) : l'en-tete d'etat passe par le tampon
// (vide aussitot), puis les sommets sont ecrits un a un dans les store queues, reservees pour l'entree du TA. Plus
// d'ecriture dans le tampon en RAM ni de recopie par pvr_prim. GfxPVR garde le dernier sommet en attente : il sait
// alors s'il termine la bande (drapeau EOL) avant de l'envoyer.
bool PvrHalKos::directBegin(uint32_t tex, bool blend) {
#ifdef EMI_FACEDIRECT
	_directFaces = true;
#endif
	if (!_directFaces || !_direct || !_inFrame || _curView || g_pvrHold || _dqOpen) return false;
	if (tex && !texUsable(tex)) return false;
	ensureScene();
	setState(tex, blend ? 1 : 0, 1);
	flushPrims(); // en-tete (et tout ce qui precede) envoye avant les sommets
	_dqBase = (uint32_t *)sq_lock((void *)PVR_TA_INPUT);
	_dqN = 0;
	_dqOpen = true;
	return true;
}

// Patch stripdirect (log 029 : faces = 24 % du bar, dont l'ecriture des sommets dans le tampon de 128 Ko puis leur
// relecture par sq_fast_cpy, ~7 %) : les bandes deja construites partent directement dans les store queues.
uint32_t *PvrHalKos::directBeginStrip(uint32_t tex, bool blend, int depth) {
	if (!_direct || !_inFrame || _curView || g_pvrHold || _dqOpen) return nullptr;
	if (tex && !texUsable(tex)) return nullptr;
	ensureScene();
	setState(tex, blend ? 1 : 0, depth);
	flushPrims(); // en-tete (et tout ce qui precede) envoye avant les sommets
	_dqBase = (uint32_t *)sq_lock((void *)PVR_TA_INPUT);
	_dqN = 0;
	_dqOpen = true;
	return _dqBase;
}

void PvrHalKos::directEnd(int verts, int tris) {
	if (!_dqOpen) return;
	sq_unlock();
	_dqOpen = false;
	_stVerts += verts; _stTris += tris;
}

void PvrHalKos::stripCommit(int used, int tris) {
	_recN[_recCur] = _resBase + (used > 0 ? used : 0);
	_stVerts += used; _stTris += tris;
	flushPrims();
}

void PvrHalKos::drawTriMode(uint32_t tex, const PvrMath::ScreenVert v[3], int blendMode, bool depth) {
	if (!_inFrame) return;
	if (tex && !texUsable(tex)) return;
	_stTris++;
	ensureScene();
	setState(tex, blendMode, depth ? 2 : 0);
	for (int i = 0; i < 3; i++)
		emitV(v[i].x, v[i].y, depth ? v[i].z : 1.0f, v[i].u, v[i].v, v[i].argb, i == 2);
}

// Image affichee : framebuffer 640x480 RGB565 lineaire en VRAM (zone 32 bits), adresse lue dans PVR_FB_ADDR.
// Sert aux transitions d'EMI (MakeScreenTextures : l'ecran est decoupe en 8 textures puis anime).
bool PvrHalKos::readScreen(int x, int y, int w, int h, uint8_t *rgba) {
	const uint32_t base = PVR_GET(PVR_FB_ADDR) & 0x7fffff;
	const volatile uint16_t *fb = (const volatile uint16_t *)(0xa5000000u + base);
	for (int j = 0; j < h; j++) {
		const int sy = y + j;
		for (int i = 0; i < w; i++, rgba += 4) {
			const int sx = x + i;
			if (sx >= 640 || sy >= 480) { rgba[0] = rgba[1] = rgba[2] = 0; rgba[3] = 255; continue; }
			const uint16_t p = fb[sy * 640 + sx];
			rgba[0] = (uint8_t)(((p >> 11) & 31) * 255 / 31);
			rgba[1] = (uint8_t)(((p >> 5) & 63) * 255 / 63);
			rgba[2] = (uint8_t)((p & 31) * 255 / 31);
			rgba[3] = 255;
		}
	}
	return true;
}

// ---- Captures d'ecran par rendu en texture ----
// Les transitions d'EMI (MakeScreenTextures) decoupent l'image affichee en 8 textures. Lire le framebuffer en VRAM
// ne marche pas sous emulateur (Flycast garde l'image cote GPU) : on rejoue plutot l'image precedente, enregistree
// bloc par bloc, dans une texture RGB565 1024x512 non twiddled (rendu en texture du PVR), puis chaque specialty
// devient une "vue" (sous-rectangle) de cette texture. Possible seulement entre deux images (scene non ouverte).
bool PvrHalKos::renderCapture(bool older) {
	// older : entre endFrame et beginFrame, l'avant-derniere image (tampon _recCur, pas encore vide)
	if (g_pvrHold) return false;
	if (_direct) return captureFromFramebuffer();
	const int prev = older ? _recCur : _recCur ^ 1;
	if (_sceneOpen || !_recOk[prev] || _recN[prev] == 0) {
		static int nfail = 0;
		if (nfail < 5) { nfail++; fprintf(stderr, "PVR capture d'ecran impossible : scene %s, enregistrement %s, %u blocs\n",
			_sceneOpen ? "ouverte" : "fermee", _recOk[prev] ? "valide" : (_rec[prev] ? "invalide" : "absent"), (unsigned)_recN[prev]); }
		return false;
	}
	if (!_cap) {
		_cap = allocVram(capBytes());
		if (!_cap) return false;
		_used += capBytes();
	}
	const uint64_t t0 = timer_ms_gettime64();
	pvr_wait_ready();
	uint32_t rx = 1024, ry = 512; // pas de ligne 1024 pixels ; rendu 640x480 (taille de l'ecran)
	pvr_scene_begin_txr(_cap, &rx, &ry);
	pvr_list_begin(PVR_LIST_TR_POLY);
	pvr_prim(_rec[prev], (size_t)_recN[prev] * 32); // envoi en bloc (store queues)
	pvr_list_finish();
	pvr_scene_finish();
	pvr_wait_ready();
	pvr_wait_render_done();
	static int nlog = 0;
	if (nlog < 10) { nlog++; fprintf(stderr, "PVR capture d'ecran par rendu en texture : %u blocs rejoues en %u ms\n", (unsigned)_recN[prev], (unsigned)(timer_ms_gettime64() - t0)); }
	return true;
}

// Mode direct : l'image affichee (framebuffer RGB565 640x480, zone 32 bits de la VRAM) est recopiee dans la texture
// de capture non twiddled, a mi-resolution (512x256, patch caphalf). Sur console seulement : sous Flycast, le framebuffer n'est relu que si l'option de
// copie des rendus vers la VRAM est active (sinon capture noire ; EMI_RECORD=1 pour l'ancien mode).
bool PvrHalKos::captureFromFramebuffer() {
	if (_sceneOpen) return false;
	if (!_cap) {
		// Sans eviction (log 041) : evincer le decor pour la vignette (19 evictions) faisait recharger ses tuiles
		// juste apres (images de 200 a 290 ms) ; si la VRAM libre ne suffit pas, miniature du decor a la place.
		_cap = allocVram(capBytes(), false);
		// VRAM libre insuffisante (log 002 du 29/11, Melee, 4,9 Mo de textures) : sans capture, les menus passent
		// par le repli (lecture du framebuffer, 8 textures recreees) et le jeu s'est fige (PVR qui ne rend plus,
		// menu absent, musique continue). On revient alors a l'allocation avec eviction : le decor se recharge
		// ensuite (une image lente), mais le menu s'affiche.
		if (!_cap) {
			fprintf(stderr, "PVR capture : %u Ko de VRAM libres, eviction du decor pour la capture\n",
				(unsigned)(pvr_mem_available() / 1024));
			_cap = allocVram(capBytes(), true);
		}
		if (!_cap) return false;
		_used += capBytes();
	}
	const uint64_t t0 = timer_ms_gettime64();
	pvr_wait_render_done();
	const uint32_t base = PVR_GET(PVR_FB_ADDR) & 0x7fffff;
	const volatile uint32_t *fb = (const volatile uint32_t *)(0xa5000000u + base);
	volatile uint32_t *dst = (volatile uint32_t *)(((uintptr_t)_cap & 0x1fffffff) | 0xa0000000u);
	{
		PvrBusLock bl;
		// mi-resolution (patch caphalf) : un pixel sur deux, une ligne sur deux. Mot de 32 bits = 2 pixels (petit
		// boutiste : pixel pair dans les 16 bits bas) ; deux mots sources -> pixels 4i et 4i+2 -> un mot destination.
		for (int y = 0; y < 240; y++) {
			const volatile uint32_t *s = fb + (2 * y) * 320;
			volatile uint32_t *d = dst + y * 256;
			for (int i = 0; i < 160; i++) d[i] = (s[2 * i] & 0xffffu) | (s[2 * i + 1] << 16);
		}
	}
	static int nlog = 0;
	if (nlog < 10) { nlog++; fprintf(stderr, "PVR capture d'ecran par copie de l'image affichee en %u ms\n", (unsigned)(timer_ms_gettime64() - t0)); }
	return true;
}

const uint16_t *PvrHalKos::captureScreen(bool older) {
	if (older) {
		if (_inFrame || !renderCapture(true)) return nullptr;
		_capFrame = (uint32_t)-1; // texture : pas l'image courante
		return (const uint16_t *)_cap;
	}
	if (_capFrame != _frame || !_cap) {
		if (!renderCapture()) return nullptr;
		_capFrame = _frame;
	}
	return (const uint16_t *)_cap;
}

uint32_t PvrHalKos::texCreateScreenView(int x, int y, int w, int h) {
	if (w <= 0 || h <= 0) return 0;
	if (_capFrame != _frame || !_cap) { // une seule capture par intervalle entre deux images
		if (!renderCapture()) return 0;
		_capFrame = _frame;
	}
	PvrHalKosTex t;
	t.ptr = _cap; t.w = capW(); t.h = capH(); t.fmt = PVR_TXRFMT_RGB565 | PVR_TXRFMT_NONTWIDDLED; t.live = true;
	t.view = true;
	t.u0 = x / 1024.f; t.v0 = y / 512.f; t.su = w / 1024.f; t.sv = h / 512.f;
	t.last = _frame;
	_capViews++;
	_nCreate++;
	if (!_free.empty()) { uint32_t id = _free.back(); _free.pop_back(); _tex[id] = t; return id; }
	_tex.push_back(t);
	return (uint32_t)_tex.size() - 1;
}

// ---- Videos : convertisseur YUV materiel du PVR ----
// Le TA recoit des macroblocs 16x16 en YUV 4:2:0 (64 octets U, 64 octets V, puis 4 blocs Y 8x8 : haut-gauche,
// haut-droite, bas-gauche, bas-droite) et ecrit une texture YUV422 non twiddled a l'adresse PVR_YUV_ADDR.
// Envoi par les store queues, par paquets de 32 octets. La largeur de la texture (puissance de 2) est completee
// par des macroblocs vides : plus simple et sur, pour ~1 ms de surcout par image en 640x480.
uint32_t PvrHalKos::texCreateYuv(int w, int h) {
	if (w <= 0 || h <= 0 || (w & 15) || (h & 15) || w > 1024 || h > 1024) return 0;
	int tw = 16, th = 16;
	while (tw < w) tw <<= 1;
	while (th < h) th <<= 1;
	// Largeur non puissance de 2 (640) : texture "stride", le convertisseur ecrit des lignes de w pixels (ligne =
	// nombre de macroblocs x 16). 640x512 = 640 Ko au lieu de 1 Mo en 1024x512, et pas de macroblocs vides a envoyer.
	const bool stride = w < tw && (w & 31) == 0 && w <= 31 * 32;
	// Stride : seulement les h lignes de l'image (le convertisseur n'ecrit que mbH x 16 lignes ; la video est dessinee
	// avec v1 = h / th, le centre de la derniere ligne de pixels tombe sur la ligne h - 1 de la texture) : 600 Ko au
	// lieu de 640 Ko en 640x480 (video-mem).
	const uint32_t bytes = stride ? (uint32_t)w * h * 2 : (uint32_t)PvrTex::bytes(tw, th);
	void *p = allocVram(bytes, false); // video : jamais au prix du decor
	if (!p) return 0;
	PvrHalKosTex t = {p, tw, th, PVR_TXRFMT_YUV422 | PVR_TXRFMT_NONTWIDDLED | (stride ? PVR_TXRFMT_X32_STRIDE : 0), true};
	t.stride = stride ? w : 0;
	t.sz = bytes;
	t.cat = kCatLinear;
	fprintf(stderr, "PVR texture video YUV %dx%d%s (image %dx%d, %u Ko, conversion materielle)\n", stride ? w : tw, th,
		stride ? " stride" : "", w, h, (unsigned)(bytes / 1024));
	return addTex(t);
}

namespace {
struct SqWriter {
	uint32_t *base;
	unsigned n;
	inline uint32_t *next() { return base + ((n++ & 1) << 3); } // alterne SQ0 / SQ1
};
// 4 lignes de 8 octets (rangees r0..r0+3) d'un plan -> un paquet de 32 octets
inline void push4Rows(SqWriter &w, const uint8_t *src, int pitch) {
	uint32_t *d = w.next();
	for (int r = 0; r < 4; r++, src += pitch) {
		const uint32_t *s32 = (const uint32_t *)src;
		d[r * 2] = s32[0];
		d[r * 2 + 1] = s32[1];
	}
	sq_flush(d);
}
inline void pushZero(SqWriter &w) {
	// volatile : sinon GCC remplace ces 8 ecritures par un appel a memset (des milliers par image)
	volatile uint32_t *d = w.next();
	d[0] = 0; d[1] = 0; d[2] = 0; d[3] = 0; d[4] = 0; d[5] = 0; d[6] = 0; d[7] = 0;
	sq_flush((void *)d);
}
}

void PvrHalKos::waitRenderDone() {
	yuvSync();
	pvr_wait_render_done();
}

bool PvrHalKos::texUploadYuv420(uint32_t id, const uint8_t *y, const uint8_t *u, const uint8_t *v, int w, int h, int yPitch, int uvPitch) {
	if (!texUsable(id) || !y || !u || !v || (w & 15) || (h & 15)) return false;
	if ((((uintptr_t)y) | ((uintptr_t)u) | ((uintptr_t)v) | (uintptr_t)yPitch | (uintptr_t)uvPitch) & 3) return false;
	const PvrHalKosTex &t = _tex[id];
	if (w > t.w || h > t.h) return false;
	if (t.stride && w != t.stride) return false;
	const int mbW = w >> 4, mbH = h >> 4, mbTex = (t.stride ? t.stride : t.w) >> 4;
	yuvSync(); // conversion precedente finie avant de reconfigurer le convertisseur
	if (t.stride) pvr_txr_set_stride(t.stride); // registre global : seules les videos utilisent le stride
	PVR_SET(PVR_YUV_ADDR, ((uint32_t)(uintptr_t)t.ptr) & 0xffffff);
	PVR_SET(PVR_YUV_CFG, (0u << 24) | ((uint32_t)(mbH - 1) << 8) | (uint32_t)(mbTex - 1)); // 4:2:0
	(void)PVR_GET(PVR_YUV_CFG); // lecture obligatoire apres configuration
	flushPrims(); // les polygones en attente passent avant les macroblocs (meme entree du TA)
	SqWriter sw = {sq_lock((void *)PVR_TA_YUV_CONV), 0};
	for (int my = 0; my < mbH; my++) {
		const uint8_t *yRow = y + (size_t)my * 16 * yPitch;
		const uint8_t *uRow = u + (size_t)my * 8 * uvPitch;
		const uint8_t *vRow = v + (size_t)my * 8 * uvPitch;
		for (int mx = 0; mx < mbW; mx++) {
			const uint8_t *ub = uRow + mx * 8, *vb = vRow + mx * 8, *yb = yRow + mx * 16;
			push4Rows(sw, ub, uvPitch); push4Rows(sw, ub + 4 * uvPitch, uvPitch);
			push4Rows(sw, vb, uvPitch); push4Rows(sw, vb + 4 * uvPitch, uvPitch);
			for (int blk = 0; blk < 4; blk++) {
				const uint8_t *b = yb + (blk & 1) * 8 + (blk >> 1) * 8 * yPitch;
				push4Rows(sw, b, yPitch); push4Rows(sw, b + 4 * yPitch, yPitch);
			}
		}
		for (int mx = mbW; mx < mbTex; mx++) // remplissage jusqu'a la largeur de la texture
			for (int k = 0; k < 12; k++) pushZero(sw);
	}
	sq_unlock();
	_yuvWant = (uint32_t)mbH * (uint32_t)mbTex;
	_yuvT0 = timer_us_gettime64();
	return true;
}

// Attente de la fin de la conversion (PVR_YUV_STAT = macroblocs convertis depuis la configuration). Sur la console, le
// convertisseur travaille apres coup, a son rythme : sans attente, l'image pouvait etre dessinee (ou l'image suivante
// configuree) avant la fin -> macroblocs non ecrits ou ecrits ailleurs, le quadrillage vert vu sur la vraie console
// (Flycast convertit instantanement). L'attente est differee jusqu'au prochain envoi au TA : le decodage continue
// pendant la conversion. Emulateur sans ce compteur (reste a 0) : apres deux attentes vaines a 0, on n'attend plus.
void PvrHalKos::yuvSync() {
	if (!_yuvWant)
		return;
	const uint32_t want = _yuvWant;
	_yuvWant = 0;
	static int statDead = 0;
	if (statDead >= 2) return;
	const uint64_t t0 = _yuvT0, tw = timer_us_gettime64();
	uint32_t got = 0;
	while ((got = PVR_GET(PVR_YUV_STAT) & 0x1fff) < want && timer_us_gettime64() - t0 < 30000)
		;
	if (got == 0) {
		if (++statDead >= 2) fputs("PVR YUV : compteur de conversion absent (emulateur ?), plus d'attente\n", stderr);
		return;
	}
	statDead = 0;
	static uint32_t nLate = 0, nMax = 0, nWaitMax = 0;
	const uint64_t tn = timer_us_gettime64();
	const uint32_t us = (uint32_t)(tn - t0), waited = (uint32_t)(tn - tw);
	if (us > nMax) nMax = us;
	if (waited > nWaitMax) nWaitMax = waited;
	if (got < want && nLate++ < 8)
		fprintf(stderr, "PVR YUV : conversion incomplete apres 30 ms (%u/%u macroblocs)\n", (unsigned)got, (unsigned)want);
	static uint32_t nRep = 0;
	if ((++nRep % 600) == 1)
		fprintf(stderr, "PVR YUV : conversion max %u us, attente reelle max %u us, %u incompletes\n", (unsigned)nMax,
			(unsigned)nWaitMax, (unsigned)nLate);
}
