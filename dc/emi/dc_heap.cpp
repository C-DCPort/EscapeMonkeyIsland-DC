// Comptage du tas par appelant (memoire epuisee en jeu : qui tient la RAM ?).
// malloc/calloc/realloc/free sont interceptes a l'edition de liens (-Wl,--wrap=...), operator new/delete sont
// remplaces ici. Les blocs d'au moins kMin octets recoivent un en-tete de 16 octets (signature, appelant, taille) ;
// chaque appelant (adresse de retour) cumule ses octets vivants. Les petits blocs passent tels quels (sans
// en-tete : pas de surcout pour les milliers de petits objets Lua) et ne sont comptes qu'en total.
// free reconnait un bloc a en-tete par sa double signature (la seconde depend de l'adresse) ; tout autre bloc
// (petit, memalign, alloue en interne par la libc) est rendu tel quel.
// Rapport : dc_heap_report() (L+R+B, et automatiquement si new manque de memoire). Adresses a resoudre avec
// tools/dc_prof.py (lignes HEAP).
#include <kos.h>
#include <malloc.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <new>
#include <unistd.h>
#include "dc_savemem.h"
extern "C" volatile int g_dcCrumbOn; // reperes de blocage a l'ecran (dc_console.cpp)
extern "C" void dc_crumb_draw(int slot, int code);
extern "C" int dc_crumb_main();
#ifdef EMI_HEAPTRACE
#include <fat/fs_fat.h>
extern "C" void dc_serial_write(const char *s, int n); // dc_console.cpp
#endif

extern "C" {
void *__real_malloc(size_t);
void __real_free(void *);
void *__real_realloc(void *, size_t);
void *__real_calloc(size_t, size_t);
void *dc_lua_alloc(size_t n);
void *dc_lua_realloc(void *p, size_t n);
}

namespace {
// 01/12 : memoire libre tenue a jour a chaque malloc / free (log : mallinfo a 40 % du processeur apres un
// chargement ; il parcourt tous les blocs libres du tas, des milliers apres la reconstruction, en gardant le verrou
// de malloc : le fil du son attendait et la puce rejouait ses 0,74 s en boucle). Taille d'un bloc : utile + 4.
// Ce que la libc alloue sans passer par ici (memalign...) est rattrape par un mallinfo de temps en temps.
volatile int32_t g_live = 0;
inline int32_t chunkOf(void *p) { return (int32_t)malloc_usable_size(p) + 4; }
inline void liveAdd(int32_t d) { const auto o = irq_disable(); g_live += d; irq_restore(o); }
const size_t kMin = 256;
const uint32_t kMagic = 0xE41DC0DEu;
struct Hdr { uint32_t magic, check, caller, size; };
static_assert(sizeof(Hdr) == 16, "en-tete de 16 octets (alignement 8 conserve)");
inline uint32_t checkOf(const void *user) { return (uint32_t)(uintptr_t)user ^ 0x5A17C3E9u; }

// Appelants fictifs (trace du tas) : blocs pris par ce fichier lui-meme
enum : uint32_t { kCallReserve = 1, kCallSaveArena = 2, kCallRamRoom = 3, kCallLuaZone = 4 };

#ifdef EMI_HEAPTRACE
#include "dc_heaptrace.inc"
#endif

inline void *rMalloc(size_t n, uint32_t caller = 0) {
#ifdef EMI_HEAPTRACE
	if (ht::g_on) return ht::tMalloc(n, caller);
#endif
	void *p = __real_malloc(n); if (p) liveAdd(chunkOf(p)); return p;
}
inline void rFree(void *p) {
#ifdef EMI_HEAPTRACE
	if (ht::g_on && p) { ht::tFree(p); return; }
#endif
	if (p) liveAdd(-chunkOf(p)); __real_free(p);
}
inline void *rRealloc(void *p, size_t n, uint32_t caller = 0) {
#ifdef EMI_HEAPTRACE
	if (ht::g_on) return ht::tRealloc(p, n, caller);
#endif
	const int32_t old = p ? chunkOf(p) : 0;
	void *q = __real_realloc(p, n);
	if (q) liveAdd(chunkOf(q) - old);
	return q;
}

#include "dc_luazone.inc"

enum { kSlots = 2048 };
struct Slot { uint32_t caller, bytes, count, peak; };
Slot g_slots[kSlots];
uint32_t g_tracked = 0, g_trackedPeak = 0, g_full = 0;


inline Slot *slotFor(uint32_t caller) {
	uint32_t h = (caller >> 1) * 2654435761u;
	for (int i = 0; i < 16; i++) {
		Slot &s = g_slots[(h + i) & (kSlots - 1)];
		if (s.caller == caller) return &s;
		if (!s.caller) { s.caller = caller; return &s; }
	}
	return nullptr;
}

void account(uint32_t caller, int32_t delta) {
	const auto old = irq_disable();
	Slot *s = slotFor(caller);
	if (s) {
		s->bytes += delta;
		s->count += delta > 0 ? 1 : -1;
		if (s->bytes > s->peak) s->peak = s->bytes;
	} else if (delta > 0) {
		g_full++;
	}
	g_tracked += delta;
	if (g_tracked > g_trackedPeak) g_trackedPeak = g_tracked;
	irq_restore(old);
}

inline Hdr *hdrOf(void *user) {
	if (!user || ((uintptr_t)user & 7)) return nullptr;
	Hdr *h = (Hdr *)user - 1;
	return (h->magic == kMagic && h->check == checkOf(user)) ? h : nullptr;
}


// Reserve de secours : 192 Ko pris quand la RAM le permet, rendus au premier malloc/new refuse (tas morcele dans
// le menu des options : "MEMOIRE EPUISEE (new)" sur 62 Ko, plantage). Reprise plus tard (dc_heap_tick).
const size_t kReserve = 192 * 1024;
void *g_reserve = nullptr;
volatile uint32_t g_reserveUsed = 0, g_reserveAsk = 0, g_reserveCaller = 0, g_reserveLogged = 0;

void *realOrReserve(size_t n, uint32_t caller) {
	void *p = rMalloc(n, caller);
	if (!p && g_reserve) {
		const auto old = irq_disable(); // pris par un seul fil
		void *r = g_reserve;
		g_reserve = nullptr;
		irq_restore(old);
		if (r) rFree(r);
		g_reserveUsed++; g_reserveAsk = (uint32_t)n; g_reserveCaller = caller;
		p = rMalloc(n, caller);
	}
	return p;
}

// Appels par appelant (lignes PROFALLOC, log 041 : malloc/free ~7 % de la phase moteur sans savoir qui alloue) :
// table sans verrou (compte approche si deux fils allouent en meme temps), videe a chaque rapport du profileur.
enum { kCallSlots = 128 };
uint32_t g_callKey[kCallSlots], g_callCnt[kCallSlots], g_callTotal = 0, g_callLost = 0;
inline void countCall(uint32_t caller) {
	g_callTotal++;
	uint32_t i = (caller >> 1) * 2654435761u >> 25; // 7 bits
	for (int t = 0; t < 8; t++, i = (i + 1) & (kCallSlots - 1)) {
		if (g_callKey[i] == caller) { g_callCnt[i]++; return; }
		if (!g_callKey[i]) { g_callKey[i] = caller; g_callCnt[i] = 1; return; }
	}
	g_callLost++;
}

// 01/12 : pendant la reconstruction d'une partie (lua_RestoreDelta), la reserve de la sauvegarde sert de secours au
// tas (bloc rendu tel quel, sans en-tete ni comptage : free le reconnait a son adresse)
volatile int g_lendSaveArena = 0;
uint32_t g_lentBlocks = 0, g_lentBytes = 0;
void *g_saveArenaMem = nullptr;
#ifdef EMI_HEAPTRACE
void ht::labels() {
	if (g_reserve) put2((kLabel << 28) | 1, (uint32_t)(uintptr_t)g_reserve);
	if (g_saveArenaMem) put2((kLabel << 28) | 2, (uint32_t)(uintptr_t)g_saveArenaMem);
}
#endif
void *lendFromArena(size_t n) {
	if (!g_lendSaveArena) return nullptr;
	void *p = dc_save_alloc(n);
	if (p) { g_lentBlocks++; g_lentBytes += (uint32_t)n; }
#ifdef EMI_HEAPTRACE
	if (p) ht::evLend(n);
#endif
	return p;
}

// 02/12 (sauvegarde dans la salle des coffres : le code de KOS ecrase par la liste des cases libres d'une MemoryPool
// de ScummVM, liens 0x0c0100e0, 0x0c010104... : un malloc avait rendu l'adresse 0x0c0100e0, alias "physique" du
// debut du programme). Toute adresse rendue hors de la RAM du tas est refusee et ecrite au journal avec sa source.
static void *checkOut(void *p, const char *src, size_t n, uint32_t caller) {
	const uint32_t a = (uint32_t)(uintptr_t)p;
	if (!p || (a >= (uint32_t)(uintptr_t)&_etext && a + n <= 0x8d000000u && a + n > a)) return p;
	static int k = 0;
	if (k < 20) {
		k++;
		fprintf(stderr, "*** HEAP adresse aberrante %08lx rendue par %s pour %u octets (appelant %08lx) : refusee\n",
			(unsigned long)a, src, (unsigned)n, (unsigned long)caller);
	}
	return nullptr;
}
// reperes de blocage a l'ecran (dc_console.cpp) : tas pris par le fil du jeu (5) ou un autre fil (6)
struct CrumbHeap {
	int sl;
	CrumbHeap() : sl(g_dcCrumbOn ? (dc_crumb_main() ? 5 : 6) : -1) { if (sl >= 0) dc_crumb_draw(sl, 8); }
	~CrumbHeap() { if (sl >= 0) dc_crumb_draw(sl, 0); }
};
void *allocFrom(size_t n, uint32_t caller) {
	CrumbHeap crumb;
	countCall(caller);
	if (n < kMin) {
		void *p = checkOut(realOrReserve(n, caller), "le tas (newlib)", n, caller);
		if (!p) p = checkOut(lz::tryAlloc(n), "une zone Lua", n, caller); // place libre des zones Lua
		return p ? p : checkOut(lendFromArena(n), "la reserve de la sauvegarde", n, caller);
	}
	Hdr *h = (Hdr *)checkOut(realOrReserve(n + sizeof(Hdr), caller), "le tas (newlib)", n + sizeof(Hdr), caller);
	if (!h) {
		void *z = checkOut(lz::tryAlloc(n), "une zone Lua", n, caller); // bloc sans en-tete : reconnu a son adresse
		return z ? z : checkOut(lendFromArena(n), "la reserve de la sauvegarde", n, caller);
	}
	void *user = h + 1;
	h->magic = kMagic; h->check = checkOf(user); h->caller = caller; h->size = (uint32_t)n;
	account(caller, (int32_t)n);
	return user;
}

void freeIt(void *p) {
	if (!p) return;
	CrumbHeap crumb;
	if (lz::regionOf((uint32_t)(uintptr_t)p) >= 0) { // bloc de la zone Lua
		mutex_lock(&lz::g_zmx);
		lz::freeBlock((uint32_t)(uintptr_t)p - 8);
		mutex_unlock(&lz::g_zmx);
		return;
	}
	if (dc_save_owns(p)) { dc_save_free(p); return; } // bloc de la reserve de la sauvegarde
	Hdr *h = hdrOf(p);
	if (!h) { rFree(p); return; }
	account(h->caller, -(int32_t)h->size);
	h->magic = 0; h->check = 0;
	rFree(h);
}

size_t sizeOf(void *p) {
	if (lz::regionOf((uint32_t)(uintptr_t)p) >= 0) return lz::sizeOfB((uint32_t)(uintptr_t)p - 8) - 4;
	if (dc_save_owns(p)) return dc_save_size(p);
	Hdr *h = hdrOf(p);
	return h ? h->size : malloc_usable_size(p);
}
} // namespace

// Patch meshevict (logs 024/025, Lua Bar -> cuisine) : demande refusee -> geometrie des modeles des acteurs restes
// dans d'autres decors rendue (emiModelEvict, engines/grim/emi/modelemi.cpp), puis nouvel essai. Seulement depuis le
// fil principal du jeu ("[kernel]") hors interruption : les autres fils (son, MP3, journal) ne touchent pas aux
// modeles mais le fil principal, lui, peut etre en train de les lire.
extern "C" unsigned int emiModelEvict(int urgent);
extern "C" int dc_try_evict(void) {
	static volatile int busy = 0;
	if (busy || irq_inside_int()) return 0;
	kthread_t *t = thd_get_current();
	if (!t || strcmp(t->label, "[kernel]") != 0) return 0;
	busy = 1;
	const unsigned int b = emiModelEvict(2);
	busy = 0;
	return b != 0;
}
// 13/12 (reproduit sous Flycast compile avec des sondes : tas plein a 0 octet en arrivant sur la plage de l'ile aux
// singes, open() d'un fichier du disque refuse par KOS (ENOMEM), Lab::createReadStreamForMember gardait le flux nul et
// le seek sautait a l'adresse 0 : redemarrage sous Flycast, console figee son en boucle) : un malloc refuse ne
// rendait rien d'autre que les modeles des autres decors, et en silence. Ici : modeles des autres decors (fil
// principal), pages du cache disque au-dela des 8 premieres, et une ligne au journal (une par seconde au plus).
// Appele aussi par le patch labopen (lab.cpp) avant de reessayer une ouverture. Rend les octets liberes.
extern "C" size_t dcIoReleasePagesTry(); // stubs.cpp
// demande refusee qui a mene a dcLowMemoryRelease (taille, appelant) : pour la ligne RAM EPUISEE
static volatile uint32_t g_lowAsk = 0, g_lowCaller = 0;
extern "C" unsigned int dcLowMemoryRelease(const char *why) {
	static volatile int busy = 0;
	if (busy || irq_inside_int()) return 0;
	busy = 1;
	const int32_t before = g_live;
	dc_try_evict();
	// 13/12 (village des singes tres lent sur console, pas sous Flycast) : chaque refus (calloc, realloc...) vidait le
	// cache disque, aussitot relu sur le GD-ROM (lent sur console, instantane sous Flycast) : a la chaine si un appelant
	// refuse revient a chaque image. Cache disque rendu une fois par 2 s au plus (le premier refus d'une rafale l'a),
	// sauf pour une ouverture de fichier ou un bloc d'au moins 32 Ko.
	static uint64_t lastIoMs = 0;
	static uint32_t calls = 0, ioSkipped = 0;
	calls++;
	const uint64_t now = timer_ms_gettime64();
	size_t io = 0;
	// sans attente : ouverture d'un fichier (sinon flux nul, plantage) et gros blocs (tampon de sauvegarde, police...)
	const bool urgent = strstr(why, "open") || strstr(why, "ouverture") || g_lowAsk >= 32 * 1024;
	if (urgent || !lastIoMs || now - lastIoMs >= 2000) {
		io = dcIoReleasePagesTry();
		if (io) lastIoMs = now;
	} else
		ioSkipped++;
	const int32_t models = before - g_live - (int32_t)io;
	const unsigned int freed = (unsigned int)(before > g_live ? before - g_live : 0);
	static uint64_t lastMs = 0;
	if (now - lastMs >= 1000) {
		lastMs = now;
		fprintf(stderr, "RAM EPUISEE (%s, %u octets demandes par %08x) : %u octets rendus (modeles %d, cache disque %u) ; "
		        "%u refus depuis la ligne precedente, cache disque garde %u fois\n", why, (unsigned)g_lowAsk,
		        (unsigned)g_lowCaller, freed, (int)(models > 0 ? models : 0), (unsigned int)io, (unsigned)calls,
		        (unsigned)ioSkipped);
		calls = 0; ioSkipped = 0;
	}
	busy = 0;
	return freed;
}
extern "C" void *__wrap_malloc(size_t n) {
	const uint32_t caller = (uint32_t)(uintptr_t)__builtin_return_address(0);
	void *p = allocFrom(n, caller);
	if (!p && dc_try_evict()) p = allocFrom(n, caller);
	if (!p) { g_lowAsk = (uint32_t)n; g_lowCaller = caller; }
	if (!p && dcLowMemoryRelease("malloc")) p = allocFrom(n, caller);
	return p;
}
// 02/12 (code de KOS ecrase pendant une sauvegarde, instruction illegale dans le minuteur) : un free d'une adresse hors
// du tas (code, donnees du programme, ROM...) faisait ecrire l'allocateur a cet endroit. Refuse et note avec
// l'appelant ; le bloc n'est pas rendu.
static bool badPtr(void *p, uint32_t caller, const char *what) {
	const uint32_t a = (uint32_t)(uintptr_t)p;
	// _etext (arch/arch.h) : fin du code ; le tas est au-dela (donnees du programme entre les deux)
	if (!p || (a >= (uint32_t)(uintptr_t)&_etext && a < 0x8d000000u && !(a & 3))) return false;
	static int n = 0;
	if (n < 30) {
		n++;
		fprintf(stderr, "*** HEAP %s d'une adresse hors du tas : %08lx par %08lx (refuse)\n", what, (unsigned long)a,
			(unsigned long)caller);
	}
	return true;
}
extern "C" void __wrap_free(void *p) {
	if (badPtr(p, (uint32_t)(uintptr_t)__builtin_return_address(0), "free")) return;
	freeIt(p);
}
extern "C" void *__wrap_calloc(size_t a, size_t b) {
	const size_t n = a * b;
	if (b && n / b != a) return nullptr;
	const uint32_t caller = (uint32_t)(uintptr_t)__builtin_return_address(0);
	void *p = allocFrom(n, caller);
	if (!p) { g_lowAsk = (uint32_t)n; g_lowCaller = caller; }
	if (!p && dcLowMemoryRelease("calloc")) p = allocFrom(n, caller); // 13/12 : voir dcLowMemoryRelease
	if (p) memset(p, 0, n);
	return p;
}
static void *reallocImpl(void *p, size_t n, uint32_t caller) {
	if (!p) return allocFrom(n, caller);
	if (!n) { freeIt(p); return nullptr; }
	if (lz::regionOf((uint32_t)(uintptr_t)p) >= 0) return dc_lua_realloc(p, n); // bloc de la zone Lua
	Hdr *h = dc_save_owns(p) ? nullptr : hdrOf(p);
	if (dc_save_owns(p)) { // bloc de la reserve : copie vers le tas
		void *q = allocFrom(n, caller);
		if (!q) return nullptr;
		const size_t old = dc_save_size(p);
		memcpy(q, p, old < n ? old : n);
		dc_save_free(p);
		return q;
	}
	if (!h && n < kMin) { // petit bloc qui reste petit : realloc normal
		void *q = rRealloc(p, n, caller);
		if (q || !g_lendSaveArena) return q;
		q = lendFromArena(n); // chargement : secours dans la reserve de la sauvegarde
		if (!q) return nullptr;
		const size_t old = malloc_usable_size(p);
		memcpy(q, p, old < n ? old : n);
		freeIt(p);
		return q;
	}
	if (h && n >= kMin) { // gros bloc qui reste gros : realloc sur place si possible
		const uint32_t oldN = h->size, oldCaller = h->caller;
		h->magic = 0;
		Hdr *nh = (Hdr *)rRealloc(h, n + sizeof(Hdr), caller);
		if (!nh) {
			h->magic = kMagic;
			void *q = lendFromArena(n); // chargement : secours dans la reserve de la sauvegarde
			if (!q) return nullptr;
			memcpy(q, p, oldN < n ? oldN : n);
			freeIt(p);
			return q;
		}
		void *user = nh + 1;
		nh->magic = kMagic; nh->check = checkOf(user); nh->caller = caller; nh->size = (uint32_t)n;
		account(oldCaller, -(int32_t)oldN);
		account(caller, (int32_t)n);
		return user;
	}
	void *q = allocFrom(n, caller); // passage petit <-> gros : copie
	if (!q) return nullptr;
	const size_t old = sizeOf(p);
	memcpy(q, p, old < n ? old : n);
	freeIt(p);
	return q;
}
// 13/12 (journal 017 : sauvegarde au village, "tampon de section de 65536 octets refuse par le tas et la reserve",
// arret) : le tampon des sections grandit par realloc, qui n'essayait ni les modeles ni le cache disque (524 Ko rendus
// juste apres par un open). En cas de refus : modeles et cache disque rendus, puis nouvel essai. Un realloc refuse
// laisse toujours l'ancien bloc intact (reallocImpl), le second essai est donc sans risque.
extern "C" void *__wrap_realloc(void *p, size_t n) {
	const uint32_t caller = (uint32_t)(uintptr_t)__builtin_return_address(0);
	if (badPtr(p, caller, "realloc")) return nullptr;
	void *q = reallocImpl(p, n, caller);
	if (!q && n) { g_lowAsk = (uint32_t)n; g_lowCaller = caller; }
	if (!q && n && dcLowMemoryRelease("realloc")) q = reallocImpl(p, n, caller);
	return q;
}

#include "dc_luazone_api.inc"

// patch savecheck (savegame.cpp) : provenance d'un bloc, pour le journal
extern "C" const char *dc_heap_owner(const void *p) {
	const uint32_t a = (uint32_t)(uintptr_t)p;
	if (lz::regionOf(a) >= 0) return "zone Lua";
	if (dc_save_owns(p)) return "reserve de la sauvegarde";
	if (a >= 0x8c010000u && a < 0x8d000000u) return hdrOf(const_cast<void *>(p)) ? "tas, gros bloc" : "tas";
	return "HORS DE LA RAM PRINCIPALE";
}

// Memoire libre (trous du tas + marge au-dessus jusqu'a la fin des 16 Mo) sans parcourir le tas : compteur g_live,
// recale par un vrai mallinfo au plus toutes les 30 s (et a chaque rapport de 10 s).
static uint32_t g_calBase = 0, g_calMs = 0;
static int32_t g_untracked = 0;
static void dcHeapCalibrate() {
	const struct mallinfo mi = mallinfo();
	const uint32_t top = (uint32_t)(uintptr_t)sbrk(0);
	g_calBase = top - (uint32_t)mi.arena;
	g_untracked = (int32_t)(mi.arena - mi.fordblks) - g_live;
	g_calMs = (uint32_t)timer_ms_gettime64();
	if (!g_calMs) g_calMs = 1;
}
extern "C" void dc_heap_stats(uint32_t *used, uint32_t *freeIn, uint32_t *room) {
	const uint32_t now = (uint32_t)timer_ms_gettime64();
	if (!g_calMs || now - g_calMs > 30000) dcHeapCalibrate();
	const uint32_t top = (uint32_t)(uintptr_t)sbrk(0);
	const uint32_t arena = top - g_calBase;
	int32_t u = g_live + g_untracked;
	if (u < 0) u = 0;
	if ((uint32_t)u > arena) u = (int32_t)arena;
	if (used) *used = (uint32_t)u;
	if (freeIn) *freeIn = arena - (uint32_t)u;
	// 13/12 : limite reelle de sbrk (mm_sbrk de KOS) = fin des 16 Mo moins la pile du noyau (64 Ko) ; avant, 64 Ko
	// comptes libres qui ne l'etaient pas ("LUA RAM : 2328 octets refuses, 266 Ko libres")
	const uint32_t lim = 0x8d000000u - 65536u;
	if (room) *room = top < lim ? lim - top : 0;
}
extern "C" size_t dc_heap_free_bytes() {
	uint32_t f = 0, r = 0;
	dc_heap_stats(nullptr, &f, &r);
	return (size_t)f + r + lz::g_free; // la place libre des zones Lua sert aussi au reste du jeu (repli)
}

// Reserve de la sauvegarde (dc_savemem.h) : prise au demarrage (dc_main.cpp), tas encore d'un seul tenant
extern "C" void dc_save_arena_init() {
	void *m = rMalloc(DC_SAVE_ARENA_SIZE, kCallSaveArena);
	g_saveArenaMem = m;
	if (dc_save_arena_setup(m, DC_SAVE_ARENA_SIZE))
		fprintf(stderr, "HEAP reserve de la sauvegarde : %u Ko a %08x\n", (unsigned)(DC_SAVE_ARENA_SIZE / 1024), (unsigned)(uintptr_t)m);
	else
		fprintf(stderr, "HEAP reserve de la sauvegarde REFUSEE (%u Ko)\n", (unsigned)(DC_SAVE_ARENA_SIZE / 1024));
}

// Pret de la reserve de la sauvegarde au tas pendant un chargement (lsave.cpp, lua_RestoreDelta) ; a la fin,
// journal de ce qui y reste (objets du jeu : la prochaine sauvegarde aura moins de place, repli sur le tas)
// 02/12 soir (vraie console, salle des coffres, tas plein : "Common::Array: failure to allocate 65536 bytes" en
// ecrivant la partie Lua, plantage) : pret aussi pendant l'ecriture de la partie Lua (lsave.cpp, patch luasavelend).
// what : "chargement" ou "sauvegarde" (journal).
static const char *g_lendWhat = "chargement";
extern "C" void dc_heap_lend_save_arena_for(int on, const char *what);
extern "C" void dc_heap_lend_save_arena(int on) {
	dc_heap_lend_save_arena_for(on, "chargement");
}
extern "C" void dc_heap_lend_save_arena_for(int on, const char *what) {
	if (what)
		g_lendWhat = what;
	if (on) {
		g_lentBlocks = g_lentBytes = 0;
		g_lendSaveArena = 1;
		return;
	}
	g_lendSaveArena = 0;
	if (!g_lentBlocks && !strcmp(g_lendWhat, "texture"))
		return; // decodage d'une texture (patch texnull) : journal seulement si la reserve a servi
	size_t sz = 0, used = 0, peak = 0, big = 0;
	unsigned fails = 0;
	dc_save_arena_stats(&sz, &used, &peak, &big, &fails);
	fprintf(stderr, "HEAP reserve de la sauvegarde pretee (%s) : %u blocs (%u Ko) pris quand le tas manquait ; "
		"%u Ko encore pris, plus grand bloc libre %u Ko\n", g_lendWhat, (unsigned)g_lentBlocks, (unsigned)(g_lentBytes / 1024),
		(unsigned)(used / 1024), (unsigned)(big / 1024));
}

// Toutes les 10 s (stubs.cpp, rapport IO) : journal de la reserve rendue, puis reprise si la RAM le permet
extern "C" void dc_heap_tick() {
	if (g_reserveUsed != g_reserveLogged) {
		g_reserveLogged = g_reserveUsed;
		fprintf(stderr, "HEAP reserve de secours rendue (%u fois) : demande de %u octets refusee par %08x\n",
		        (unsigned)g_reserveUsed, (unsigned)g_reserveAsk, (unsigned)g_reserveCaller);
	}
	dcHeapCalibrate(); // un mallinfo toutes les 10 s
	dcLuaZoneLog();
	if (!g_reserve) {
		// 13/12 (journal 010 : reserve rendue puis jamais reprise, tas en miettes sans bloc de 192 Ko) : a defaut,
		// une reserve plus petite (96 puis 64 Ko), reprise en entier plus tard si elle est rendue entre-temps
		const size_t free_ = dc_heap_free_bytes();
		void *r = nullptr;
		for (size_t sz = kReserve; !r && sz >= 64 * 1024; sz = sz == kReserve ? 96 * 1024 : sz - 32 * 1024)
			if (free_ > 4 * sz) r = rMalloc(sz, kCallReserve);
		if (r) {
			const auto old = irq_disable();
			if (!g_reserve) { g_reserve = r; r = nullptr; }
			irq_restore(old);
			if (r) rFree(r);
		}
	}
}

// Un bloc de n octets peut-il etre obtenu maintenant ? (patch ramlow, grim.cpp : caches rendus sinon). Essai reel
// (malloc puis free, sans la reserve de secours) : le tas morcele peut avoir beaucoup de RAM libre sans un seul trou
// de cette taille.
// Log 012 : au bar le bloc manquait en permanence -> caches rendus toutes les 16 images (20 fois en 10 s) pour ~0 Ko
// gagne, costumes recharges sans cesse. Reponse "non" au plus une fois sur 64 appels (~30 s de jeu).
bool emiRamRoom(size_t n) {
	static uint32_t calls = 0, lastNo = 0;
	calls++;
	void *p = rMalloc(n, kCallRamRoom);
	if (p) { rFree(p); return true; }
	if (lastNo && calls - lastNo < 64) return true;
	lastNo = calls;
	return false;
}

// demande qui a echoue (taille, appelant) : affichee par le gestionnaire de dc_console.cpp
uint32_t g_dcNewFailSize = 0, g_dcNewFailCaller = 0;
uint32_t g_dcNewFailSeq = 0; // un numero par demande refusee (etapes du gestionnaire, dc_console.cpp)

// 13/12 (journaux 010/011 : Monkey Kombat, new de 66245 octets refuse par BitmapFont::load avec 1435 Ko libres en
// miettes, arret) : avant le gestionnaire (rapport puis arret), modeles et cache disque rendus puis nouvel essai ;
// sinon le bloc est pris dans la reserve de la sauvegarde, meme hors chargement (il y reste jusqu'a son free et prive
// d'autant une sauvegarde, mais l'arret est certain sans lui). Ecrit au journal (10 fois au plus).
static void *newLastResort(size_t n, uint32_t caller) {
	void *p = nullptr;
	if (dc_try_evict()) p = allocFrom(n, caller);
	if (!p) { g_lowAsk = (uint32_t)n; g_lowCaller = caller; }
	if (!p && dcLowMemoryRelease("new")) p = allocFrom(n, caller);
	if (p) return p;
	p = checkOut(dc_save_alloc(n), "la reserve de la sauvegarde", n, caller);
	static int k = 0;
	if (k < 10) {
		k++;
		fprintf(stderr, "HEAP new de %u octets (appelant %08lx) refuse par le tas : %s\n", (unsigned)n,
		        (unsigned long)caller, p ? "pris dans la reserve de la sauvegarde" : "reserve de la sauvegarde pleine aussi");
	}
	if (p) { g_lentBlocks++; g_lentBytes += (uint32_t)n; }
	return p;
}

void *operator new(size_t n) {
	void *p = allocFrom(n ? n : 1, (uint32_t)(uintptr_t)__builtin_return_address(0));
	if (!p) p = newLastResort(n ? n : 1, (uint32_t)(uintptr_t)__builtin_return_address(0));
	if (!p) { g_dcNewFailSize = (uint32_t)n; g_dcNewFailCaller = (uint32_t)(uintptr_t)__builtin_return_address(0); g_dcNewFailSeq++; }
	while (!p) { // comme la libstdc++ : gestionnaire (dc_console.cpp : rapport puis arret)
		std::new_handler nh = std::get_new_handler();
		if (!nh) abort();
		nh();
		p = allocFrom(n ? n : 1, 0);
	}
	return p;
}
void *operator new[](size_t n) {
	void *p = allocFrom(n ? n : 1, (uint32_t)(uintptr_t)__builtin_return_address(0));
	if (!p) p = newLastResort(n ? n : 1, (uint32_t)(uintptr_t)__builtin_return_address(0));
	if (!p) { g_dcNewFailSize = (uint32_t)n; g_dcNewFailCaller = (uint32_t)(uintptr_t)__builtin_return_address(0); g_dcNewFailSeq++; }
	while (!p) {
		std::new_handler nh = std::get_new_handler();
		if (!nh) abort();
		nh();
		p = allocFrom(n ? n : 1, 0);
	}
	return p;
}
void *operator new(size_t n, const std::nothrow_t &) noexcept { return allocFrom(n ? n : 1, (uint32_t)(uintptr_t)__builtin_return_address(0)); }
void *operator new[](size_t n, const std::nothrow_t &) noexcept { return allocFrom(n ? n : 1, (uint32_t)(uintptr_t)__builtin_return_address(0)); }
void operator delete(void *p) noexcept {
	if (badPtr(p, (uint32_t)(uintptr_t)__builtin_return_address(0), "delete")) return;
	freeIt(p);
}
void operator delete[](void *p) noexcept {
	if (badPtr(p, (uint32_t)(uintptr_t)__builtin_return_address(0), "delete")) return;
	freeIt(p);
}
void operator delete(void *p, size_t) noexcept {
	if (badPtr(p, (uint32_t)(uintptr_t)__builtin_return_address(0), "delete")) return;
	freeIt(p);
}
void operator delete[](void *p, size_t) noexcept {
	if (badPtr(p, (uint32_t)(uintptr_t)__builtin_return_address(0), "delete")) return;
	freeIt(p);
}

// 02/12 (logs 022-025 : la RAM libre a l'arrivee a Lucre baisse a chaque aller-retour, 4042 -> 3358 Ko) : a chaque
// changement de decor (grim.cpp, patch decorgrowth), comparaison avec la DERNIERE ARRIVEE DANS LE MEME DECOR : ce qui
// a grossi entre deux visites (par appelant de malloc/new, blocs >= kMin, et petits blocs en tout). Lignes
// "HEAPGROW <decor> : ..." ; resoudre les adresses avec tools/dc_prof.py comme les lignes HEAP.
extern "C" void dc_heap_growth(const char *set) {
	enum { kSets = 6, kKeep = 256 };
	struct Snap { char name[16]; uint32_t n, small, tracked, used; uint32_t caller[kKeep], bytes[kKeep]; };
	static Snap s_snaps[kSets];
	static uint32_t s_next = 0;
	if (!set || !*set) return;
	Snap now;
	memset(&now, 0, sizeof now);
	strncpy(now.name, set, sizeof now.name - 1);
	const auto old = irq_disable();
	for (int i = 0; i < kSlots && now.n < kKeep; i++)
		if (g_slots[i].caller && g_slots[i].bytes >= 2048) {
			now.caller[now.n] = g_slots[i].caller;
			now.bytes[now.n] = g_slots[i].bytes;
			now.n++;
		}
	now.tracked = g_tracked;
	irq_restore(old);
	const struct mallinfo mi = mallinfo();
	now.used = (uint32_t)mi.uordblks;
	now.small = now.used > now.tracked ? now.used - now.tracked : 0;
	Snap *prev = nullptr;
	for (int k = 0; k < kSets; k++)
		if (!strcmp(s_snaps[k].name, now.name)) prev = &s_snaps[k];
	if (prev) {
		fprintf(stderr, "HEAPGROW %s depuis la derniere visite : tas %+d Ko (gros blocs %+d Ko, petits blocs %+d Ko) ; appelants :",
			now.name, ((int)now.used - (int)prev->used) / 1024, ((int)now.tracked - (int)prev->tracked) / 1024,
			((int)now.small - (int)prev->small) / 1024);
		bool used[kKeep] = {};
		for (int t = 0; t < 8; t++) {
			int best = -1, bestD = 4096;
			for (uint32_t i = 0; i < now.n; i++) {
				if (used[i]) continue;
				uint32_t before = 0;
				for (uint32_t j = 0; j < prev->n; j++)
					if (prev->caller[j] == now.caller[i]) { before = prev->bytes[j]; break; }
				const int d = (int)now.bytes[i] - (int)before;
				if (d > bestD) { bestD = d; best = (int)i; }
			}
			if (best < 0) break;
			used[best] = true;
			fprintf(stderr, " %08x %+dKo", (unsigned)now.caller[best], bestD / 1024);
		}
		fputc('\n', stderr);
		*prev = now;
	} else {
		s_snaps[s_next % kSets] = now;
		s_next++;
	}
}

// Les plus gros appelants (octets vivants) ; lignes "HEAP <Ko> Ko <blocs> blocs (max <Ko>) <adresse>"
void dc_heap_report(int top) {
	static Slot snap[kSlots]; // copie : le tableau bouge pendant l'envoi
	const auto old = irq_disable();
	memcpy(snap, g_slots, sizeof snap);
	const uint32_t tracked = g_tracked, peak = g_trackedPeak, full = g_full;
	irq_restore(old);
	const struct mallinfo mi = mallinfo();
	fprintf(stderr, "HEAP tas %u Ko utilises : %u Ko en blocs >= %u o (max %u Ko), %u Ko en petits blocs%s\n",
		(unsigned)(mi.uordblks / 1024), (unsigned)(tracked / 1024), (unsigned)kMin, (unsigned)(peak / 1024),
		(unsigned)((mi.uordblks > (int)tracked ? mi.uordblks - tracked : 0) / 1024), full ? " (table pleine : appelants non comptes)" : "");
	for (int k = 0; k < top; k++) {
		int best = -1;
		for (int i = 0; i < kSlots; i++)
			if (snap[i].caller && snap[i].bytes && (best < 0 || snap[i].bytes > snap[best].bytes)) best = i;
		if (best < 0 || snap[best].bytes < 8 * 1024) break;
		fprintf(stderr, "HEAP %5u Ko %5u blocs (max %5u Ko) %08x\n", (unsigned)(snap[best].bytes / 1024), (unsigned)snap[best].count,
			(unsigned)(snap[best].peak / 1024), (unsigned)snap[best].caller);
		snap[best].bytes = 0;
	}
}

// Lignes PROFALLOC (appele par le profileur toutes les 15 s) : les 12 appelants de malloc / new les plus frequents
extern "C" void dc_heap_dump_calls() {
	if (!g_callTotal) return;
	fprintf(stderr, "PROFALLOC %u allocations en 15 s (%u hors table), appelants :\n", (unsigned)g_callTotal, (unsigned)g_callLost);
	for (int k = 0; k < 12; k++) {
		int bi = -1;
		for (int i = 0; i < kCallSlots; i++) if (g_callCnt[i] && (bi < 0 || g_callCnt[i] > g_callCnt[bi])) bi = i;
		if (bi < 0) break;
		fprintf(stderr, "PROFALLOC %6u %x\n", (unsigned)g_callCnt[bi], (unsigned)(g_callKey[bi] - 0x8c000000u));
		g_callCnt[bi] = 0;
	}
	for (int i = 0; i < kCallSlots; i++) { g_callKey[i] = 0; g_callCnt[i] = 0; }
	g_callTotal = g_callLost = 0;
}

#ifdef EMI_HEAPTRACE
// ---- Trace du tas (dc_heaptrace.inc) : demarrage, reperes, vidage sur la carte SD ----
// Demarrage juste apres pvr_init (pvr_hal_kos.cpp) : tampon en VRAM, photo du tas, puis chaque operation est notee
extern "C" void dc_heaptrace_init() {
	using namespace ht;
	if (g_buf) return;
	uint32_t kb = EMI_HEAPTRACE_KB;
	if (kb < 64) kb *= 1024; // EMI_HEAPTRACE=2 : 2 Mo
	void *v = nullptr;
	for (; kb >= 256 && !v; kb /= 2)
		if (pvr_mem_available() > kb * 1024 + 2048 * 1024) v = pvr_mem_malloc(kb * 1024);
	if (!v) { fprintf(stderr, "HEAPTRACE : pas de VRAM pour la trace\n"); return; }
	kb *= 2; // annule le dernier /2 de la boucle
	mutex_lock(&g_mx);
	const struct mallinfo mi = mallinfo();
	const uint32_t top = (uint32_t)(uintptr_t)sbrk(0);
	g_heapBase = (top - (uint32_t)mi.arena + 7) & ~7u;
	// adresse telle que rendue par pvr_mem_malloc (vue 64 bits des textures, 0xa4...) : la meme position dans la vue
	// 32 bits (0xa5...) designe d'AUTRES octets physiques (bancs entrelaces) -> points semes dans les textures et
	// programme relu abime (journal du 02/12)
	g_buf = (volatile uint32_t *)v;
	g_bufBytes = kb * 1024;
	g_segWords = g_bufBytes / 8; // deux moities
	g_segWords &= ~1u;
	g_cur = 0; g_pos = 0; g_seq[0] = ++g_seqNext;
	put2((kStart << 28) | kVersion, kHeapEnd);
	snapshot();
	labels();
	g_on = true;
	mutex_unlock(&g_mx);
	fprintf(stderr, "HEAPTRACE : %u Ko de VRAM a %08x, tas a partir de %08x ; photo du tas : %u mots en %u us\n",
		(unsigned)kb, (unsigned)(uintptr_t)g_buf, (unsigned)g_heapBase, (unsigned)g_lastSnapWords, (unsigned)g_snapMaxUs);
}

// Repere du journal (dc_console.cpp, logPut) : position en octets depuis le demarrage, pour caler la trace sur le log
extern "C" void dc_heaptrace_mark(uint32_t logPos) {
	if (ht::g_on) ht::put2(ht::kMark << 28, logPos);
}

// Fil son (dc_backend.cpp) : ecart anormal entre deux tours ; sans verrou (file lue par la prochaine operation)
extern "C" void dc_heaptrace_sound(uint32_t gapUs) {
	using namespace ht;
	if (!g_on) return;
	const auto o = irq_disable();
	if (g_sndW - g_sndR < 32) {
		const uint32_t i = g_sndW % 32;
		g_sndQ[i][0] = gapUs;
		g_sndQ[i][1] = (uint32_t)timer_ms_gettime64();
		g_sndW = g_sndW + 1;
	}
	irq_restore(o);
}

// Vidage. En-tete (mots) : "EMHT" version base_du_tas fin_possible mots_par_moitie nb_appelants numero_du_journal
// perdus photos ; table des appelants ; nb_moities ; pour chacune : sequence, longueur, mots. Une photo finale est
// prise d'abord s'il reste la place (controle du rejeu). Sortie : fichier sur la carte SD, ou port serie (texte).
namespace {
namespace ht {
typedef bool (*Writer)(const void *p, size_t n, void *ctx);
bool dumpTo(Writer w, void *ctx, int num) {
	if (!g_buf) return false;
	mutex_lock(&g_mx);
	g_dumping = true;
	if (!g_stopped) {
		pre();
		if (!g_stopped && g_pos + g_lastSnapWords + g_lastSnapWords / 4 + 1024 < g_segWords) { snapshot(); labels(); }
	}
	uint32_t order[2], n = 0;
	const uint32_t old = g_cur ^ 1;
	if (g_len[old] && g_seq[old]) order[n++] = old;
	order[n++] = g_cur;
	const uint32_t lens[2] = {g_len[0], g_len[1]};
	const uint32_t seqs[2] = {g_seq[0], g_seq[1]};
	mutex_unlock(&g_mx);
	static uint32_t chunk[1024];
	const uint32_t hdr[10] = {0x54484d45u /* EMHT */, kVersion, g_heapBase, kHeapEnd, g_segWords, (uint32_t)kCallers,
		(uint32_t)num, (uint32_t)g_lost, g_snaps, g_snapMaxUs};
	bool ok = w(hdr, 40, ctx) && w(g_callTab, 4 * kCallers, ctx) && w(&n, 4, ctx);
	for (uint32_t k = 0; ok && k < n; k++) {
		const uint32_t sgi = order[k];
		const uint32_t len = sgi == g_cur ? (g_len[sgi] < lens[sgi] ? lens[sgi] : g_len[sgi]) : lens[sgi];
		const uint32_t sh[2] = {seqs[sgi], len};
		ok = w(sh, 8, ctx);
		const volatile uint32_t *src = g_buf + sgi * g_segWords;
		for (uint32_t i = 0; ok && i < len; ) {
			const uint32_t m = len - i < 1024 ? len - i : 1024;
			for (uint32_t j = 0; j < m; j++) chunk[j] = src[i + j];
			ok = w(chunk, 4 * m, ctx);
			i += m;
			thd_pass();
		}
	}
	g_dumping = false;
	return ok;
}

bool fileWriter(const void *p, size_t n, void *ctx) { return fwrite(p, 1, n, (FILE *)ctx) == n; }

// Port serie : lignes "HT <base64>" (76 caracteres de donnees), relues par tools/heaptrace.py dans le journal
struct B64 { uint8_t in[3]; int k; char line[84]; int len; uint32_t lines; };
void b64Flush(B64 *b) {
	if (!b->len) return;
	b->line[b->len++] = '\n';
	dc_serial_write(b->line, b->len);
	b->len = 0;
	b->lines++;
}
void b64Put3(B64 *b, int n) {
	static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	if (!b->len) { b->line[0] = 'H'; b->line[1] = 'T'; b->line[2] = ' '; b->len = 3; }
	const uint32_t v = (uint32_t)b->in[0] << 16 | (uint32_t)(n > 1 ? b->in[1] : 0) << 8 | (n > 2 ? b->in[2] : 0);
	b->line[b->len++] = t[v >> 18 & 63];
	b->line[b->len++] = t[v >> 12 & 63];
	b->line[b->len++] = n > 1 ? t[v >> 6 & 63] : '=';
	b->line[b->len++] = n > 2 ? t[v & 63] : '=';
	if (b->len >= 3 + 76) b64Flush(b);
}
bool serialWriter(const void *p, size_t n, void *ctx) {
	B64 *b = (B64 *)ctx;
	const uint8_t *s = (const uint8_t *)p;
	for (size_t i = 0; i < n; i++) {
		b->in[b->k++] = s[i];
		if (b->k == 3) { b64Put3(b, 3); b->k = 0; }
	}
	return true;
}
} // namespace ht
} // namespace

// Carte SD : /sd/emi_heap_NNN.bin (meme numero que le journal)
extern "C" void dc_heaptrace_dump(int num) {
	using namespace ht;
	if (!g_buf) return;
	char name[40];
	snprintf(name, sizeof name, "/sd/emi_heap_%03d.bin", num);
	FILE *f = fopen(name, "wb");
	bool ok = f && dumpTo(fileWriter, f, num);
	if (f && fclose(f)) ok = false;
	fs_fat_sync("/sd");
	fprintf(stderr, "HEAPTRACE : %s %s (%u perdus%s)\n", ok ? "trace ecrite dans" : "ECHEC d'ecriture de", name,
		(unsigned)g_lost, g_stopped ? ", trace arretee pendant l'ecriture" : "");
}

// Sans carte SD (journal sur le port serie, Flycast) : la trace suit le journal en texte. Format 2 (journal du 01/12 :
// la console de Flycast ne gardait que les 9 000 dernieres lignes, en-tete et table des appelants perdus) :
//   - au plus ~8 000 lignes ; chaque ligne "HT <x><base64 de 48 octets>" se decode seule (12 mots) ;
//   - ordre : E (derniers enregistrements, 6 par ligne, photos de debut de moitie retirees), C (appelants : indice,
//     adresse), S (photo du tas prise a cet instant, tas fige pendant l'envoi), H (en-tete) a la fin. Une capture
//     tronquee au debut ne perd que les evenements les plus anciens.
// tools/heaptrace.py lit directement le journal.
namespace {
namespace ht {
struct Line { uint32_t w[12]; int n; char tag; uint32_t lines; };
void lineFlush(Line *l) {
	if (!l->n) return;
	static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	while (l->n < 12) l->w[l->n++] = 0;
	char out[3 + 1 + 64 + 1];
	out[0] = 'H'; out[1] = 'T'; out[2] = ' '; out[3] = l->tag;
	const uint8_t *b = (const uint8_t *)l->w; // petit-boutiste comme le PC
	int o = 4;
	for (int i = 0; i < 48; i += 3) {
		const uint32_t v = (uint32_t)b[i] << 16 | (uint32_t)b[i + 1] << 8 | b[i + 2];
		out[o++] = t[v >> 18 & 63]; out[o++] = t[v >> 12 & 63]; out[o++] = t[v >> 6 & 63]; out[o++] = t[v & 63];
	}
	out[o++] = '\n';
	dc_serial_write(out, o);
	l->n = 0;
	l->lines++;
	if (!(l->lines & 63)) thd_pass();
}
inline void linePut(Line *l, uint32_t v) { l->w[l->n++] = v; if (l->n == 12) lineFlush(l); }
inline void lineTag(Line *l, char tag) { lineFlush(l); l->tag = tag; }

// parcours des enregistrements d'une moitie (photos sautees) : appelle f(w0, w1) pour ceux d'indice >= from
template <class F> uint32_t forRecords(uint32_t sgi, uint32_t len, uint32_t from, uint32_t idx, F f) {
	const volatile uint32_t *s = g_buf + sgi * g_segWords;
	for (uint32_t i = 0; i + 1 < len; ) {
		const uint32_t w0 = s[i];
		if (w0 >> 28 == kSnap) { i += 2 + (w0 & 0xffffff); continue; }
		if (idx >= from) f(w0, s[i + 1]);
		idx++;
		i += 2;
	}
	return idx;
}
} // namespace ht
} // namespace

extern "C" void dc_heaptrace_dump_serial() {
	using namespace ht;
	if (!g_buf) return;
	const uint32_t kMaxLines = 7800;
	char m[128];
	int k = snprintf(m, sizeof m, "===== TRACE DU TAS (format 2, base64) =====\n");
	dc_serial_write(m, k);
	mutex_lock(&g_mx);
	g_dumping = true;
	if (!g_stopped) pre();
	const uint32_t ms = (uint32_t)timer_ms_gettime64();
	uint32_t order[2], n = 0;
	const uint32_t old = g_cur ^ 1;
	if (g_len[old] && g_seq[old]) order[n++] = old;
	order[n++] = g_cur;
	const uint32_t lens[2] = {g_len[0], g_len[1]};
	mutex_unlock(&g_mx);
	uint32_t ncall = 0;
	for (uint32_t i = 1; i < kCallers; i++) if (g_callTab[i]) ncall++;
	// lignes : appelants (6 par ligne), photo (~ derniere taille + 30 %), en-tete ; le reste pour les evenements
	const uint32_t snapLines = (g_lastSnapWords + g_lastSnapWords * 3 / 10) / 12 + 64;
	const uint32_t callLines = (ncall + 5) / 6;
	const uint32_t evLines = kMaxLines > snapLines + callLines + 16 ? kMaxLines - snapLines - callLines - 16 : 256;
	uint32_t total = 0;
	for (uint32_t q = 0; q < n; q++) total = forRecords(order[q], lens[order[q]], 0xffffffffu, total, [](uint32_t, uint32_t) {});
	const uint32_t want = evLines * 6;
	const uint32_t from = total > want ? total - want : 0;
	static Line l;
	l.n = 0; l.lines = 0;
	lineTag(&l, 'E');
	uint32_t idx = 0;
	for (uint32_t q = 0; q < n; q++)
		idx = forRecords(order[q], lens[order[q]], from, idx, [](uint32_t a, uint32_t b) { linePut(&l, a); linePut(&l, b); });
	const uint32_t sent = total - from;
	lineTag(&l, 'C');
	for (uint32_t i = 1; i < kCallers; i++) if (g_callTab[i]) { linePut(&l, i); linePut(&l, g_callTab[i]); }
	// photo du tas : verrou tenu pendant tout l'envoi (aucun malloc trace ne peut changer le tas)
	lineTag(&l, 'S');
	mutex_lock(&g_mx);
	const uint32_t top = (uint32_t)(uintptr_t)sbrk(0);
	uint32_t c = g_heapBase, words = 0, flags = 0;
	while (c + 16 <= top) {
		const uint32_t sz = *(volatile uint32_t *)(c + 4) & ~7u;
		if (sz < 16 || c + sz > top) { flags |= 2; break; }
		const uint32_t nx = c + sz;
		const bool inuse = nx + 8 <= top && (*(volatile uint32_t *)(nx + 4) & 1);
		uint32_t w = (sz >> 3) & 0x1fffff;
		uint32_t cw = 0;
		bool hasC = false;
		if (inuse && sz >= 8 + sizeof(Hdr)) {
			const Hdr *h = (const Hdr *)(c + 8);
			if (h->magic == kMagic && h->check == checkOf(h + 1)) { cw = cidx(h->caller); hasC = true; }
		}
		if (inuse) w |= 1u << 21;
		if (hasC) w |= 1u << 22;
		linePut(&l, w); words++;
		if (hasC) { linePut(&l, cw); words++; }
		c = nx;
	}
	void *res = g_reserve;
	mutex_unlock(&g_mx);
	lineTag(&l, 'H');
	const uint32_t hdr[12] = {0x32484d45u /* EMH2 */, 2, g_heapBase, kHeapEnd, top, words, flags, sent, total,
		(uint32_t)g_lost, ms, (uint32_t)(uintptr_t)res};
	for (int i = 0; i < 12; i++) linePut(&l, hdr[i]);
	lineFlush(&l);
	g_dumping = false;
	k = snprintf(m, sizeof m, "===== FIN DE LA TRACE (%u lignes : %u evenements sur %u, %u mots de photo, %u perdus) =====\n",
		(unsigned)l.lines, (unsigned)sent, (unsigned)total, (unsigned)words, (unsigned)g_lost);
	dc_serial_write(m, k);
}
#endif
