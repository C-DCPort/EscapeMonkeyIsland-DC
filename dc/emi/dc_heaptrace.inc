// Trace du tas (build EMI_HEAPTRACE=1, inclus par dc_heap.cpp dans son espace anonyme).
//
// But : rejouer sur PC, a l'octet pres, ce que fait le tas de la DC pendant un chargement (morcellement, demandes
// refusees avec de la RAM libre, blocages de l'allocateur pendant que le son decroche). Chaque malloc / free /
// realloc reel (adresse rendue par la libc, taille du bloc, appelant, fil) est note dans un tampon en VRAM (la RAM
// mesuree n'est pas touchee : seuls la table des appelants, 16 Ko, et ce code sont en plus).
//
// Le tampon est coupe en deux moities. Chacune commence par une photo complete du tas (parcours des blocs de
// dlmalloc : taille, libre / pris, appelant des blocs a en-tete) ; quand la moitie courante est pleine, on passe a
// l'autre (la plus ancienne est ecrasee) avec une nouvelle photo. Au moins une demi-trace d'historique est donc
// toujours disponible, et le rejeu part d'une photo exacte.
//
// L + R + Y (et les arrets sur erreur / memoire epuisee) : journal, puis /sd/emi_heap_NNN.bin (meme numero), avec
// une photo finale qui sert de controle au rejeu. Analyse : tools/heaptrace.py.
//
// Enregistrements de 2 mots (32 bits) ; w0 >> 28 = type :
//   0 ALLOC  w0 = fil << 21 | (ptr - 0x8c000000) >> 3   w1 = (taille du bloc >> 3) << 12 | appelant
//   1 FREE   idem (appelant 0)
//   2 FAIL   w0 = fil << 21 | appelant                   w1 = taille demandee
//   3 MARK   w0 = 0                                       w1 = position dans le journal (octets depuis le demarrage)
//   4 TIME   w0 = ms (28 bits)                            w1 = sommet du tas (sbrk(0))
//   5 STALL  w0 = duree en us                             w1 = fil << 8 | operation (0 malloc, 1 free, 2 realloc)
//   6 SOUND  w0 = ecart entre deux tours du fil son (us)  w1 = ms
//   7 SNAP   w0 = nombre de mots qui suivent | drapeaux << 24 (1 = tronquee)   w1 = premier bloc du tas
//            mots : taille >> 3 (21 bits) | pris << 21 | mot d'appelant qui suit << 22
//   8 LABEL  w0 = 1 reserve de secours, 2 reserve de la sauvegarde             w1 = ptr
//   9 LEND   w0 = fil << 21 | appelant                   w1 = taille (bloc pris dans la reserve de la sauvegarde)
//  10 START  w0 = version                                 w1 = fin du tas possible
//  11 LOST   w0 = enregistrements perdus (tampon plein pendant un vidage)
#include <dc/pvr.h>
#include <kos/mutex.h>
#include <arch/irq.h>
#include <arch/timer.h>

namespace ht {
enum : uint32_t { kAlloc = 0, kFree, kFail, kMark, kTime, kStall, kSound, kSnap, kLabel, kLend, kStart, kLost };
const uint32_t kVersion = 1;
const uint32_t kStallUs = 300;   // operation plus longue : enregistrement STALL
const uint32_t kMargin = 512;    // mots gardes libres en fin de moitie (une operation + file du son + interruptions)
const uint32_t kHeapEnd = 0x8d000000u;
#ifndef EMI_HEAPTRACE_KB
#define EMI_HEAPTRACE_KB 1536
#endif

volatile bool g_on = false;
volatile uint32_t *g_buf = nullptr; // VRAM (vue 64 bits des textures, adresse de pvr_mem_malloc)
uint32_t g_bufBytes = 0, g_segWords = 0;
uint32_t g_cur = 0, g_pos = 0;
uint32_t g_len[2] = {0, 0}, g_seq[2] = {0, 0}, g_seqNext = 0;
uint32_t g_heapBase = 0, g_lastMs = 0xffffffffu, g_lastTop = 0, g_lastSnapWords = 0;
volatile uint32_t g_lost = 0, g_lostLogged = 0;
volatile bool g_stopped = false, g_dumping = false;
mutex_t g_mx = MUTEX_INITIALIZER;
uint32_t g_snaps = 0, g_snapMaxUs = 0;

// Table des appelants : l'indice (12 bits) est l'emplacement ; 0 = inconnu
enum { kCallers = 4096 };
uint32_t g_callTab[kCallers];
uint32_t cidx(uint32_t c) {
	if (!c) return 0;
	const uint32_t h = (c >> 1) * 2654435761u >> 20;
	for (uint32_t i = 0; i < 64; i++) {
		const uint32_t k = (h + i) & (kCallers - 1);
		if (!k) continue;
		if (g_callTab[k] == c) return k;
		if (!g_callTab[k]) { g_callTab[k] = c; return k; }
	}
	return 0;
}

inline uint32_t tid() {
	if (irq_inside_int()) return 0x7f;
	kthread_t *t = thd_get_current();
	return t ? (uint32_t)t->tid & 0x7f : 0x7e;
}

// ecriture d'un enregistrement : sans danger depuis une interruption ; perdu si la moitie est pleine
inline void put2(uint32_t a, uint32_t b) {
	const auto o = irq_disable();
	if (g_stopped || g_pos + 2 > g_segWords) { g_lost++; irq_restore(o); return; }
	volatile uint32_t *s = g_buf + g_cur * g_segWords;
	s[g_pos] = a;
	s[g_pos + 1] = b;
	g_pos += 2;
	g_len[g_cur] = g_pos;
	irq_restore(o);
}

inline uint32_t off3(const void *p) { return (((uint32_t)(uintptr_t)p - 0x8c000000u) >> 3) & 0x1fffff; }

// Photo du tas, ecrite a la position courante (verrou de la trace tenu ; le tas ne bouge pas sauf malloc
// depuis une interruption, rare). Parcours des blocs de dlmalloc : [prev_size][size|bits][donnees...] ; un bloc
// est pris si le bit PREV_INUSE du suivant est mis ; le dernier (top) est libre.
void snapshot() {
	const uint64_t t0 = timer_us_gettime64();
	volatile uint32_t *s = g_buf + g_cur * g_segWords;
	if (g_pos + 4 > g_segWords) { g_stopped = true; return; }
	const uint32_t at = g_pos;
	g_pos += 2;
	const uint32_t top = (uint32_t)(uintptr_t)sbrk(0);
	uint32_t c = g_heapBase, n = 0, flags = 0;
	while (c + 16 <= top) {
		const uint32_t sz = *(volatile uint32_t *)(c + 4) & ~7u;
		if (sz < 16 || c + sz > top) { flags |= 2; break; } // bloc incoherent : photo arretee la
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
		if (g_pos + 1 + (hasC ? 1 : 0) + 2 > g_segWords) { flags |= 1; break; }
		s[g_pos++] = w;
		n++;
		if (hasC) { s[g_pos++] = cw; n++; }
		c = nx;
	}
	if (g_pos & 1) { s[g_pos++] = 0; n++; } // remplissage : enregistrements alignes sur 2 mots
	s[at] = (kSnap << 28) | (flags << 24) | (n & 0xffffff);
	s[at + 1] = g_heapBase;
	g_len[g_cur] = g_pos;
	g_lastSnapWords = n;
	g_snaps++;
	const uint32_t us = (uint32_t)(timer_us_gettime64() - t0);
	if (us > g_snapMaxUs) g_snapMaxUs = us;
	g_lastMs = 0xffffffffu; // TIME complet juste apres
}

void labels(); // dc_heap.cpp : reserve de secours, reserve de la sauvegarde

// moitie suivante (verrou tenu, interruptions permises) ; pendant un vidage : trace arretee (la moitie en cours
// d'ecriture sur la carte ne doit pas etre ecrasee)
void nextSeg() {
	if (g_dumping) { g_stopped = true; return; }
	const auto o = irq_disable();
	g_cur ^= 1;
	g_pos = 0;
	g_len[g_cur] = 0;
	g_seq[g_cur] = ++g_seqNext;
	irq_restore(o);
	snapshot();
	labels();
}

// file des decrochages du son (le fil son ne prend jamais le verrou de la trace)
volatile uint32_t g_sndQ[32][2];
volatile uint32_t g_sndW = 0, g_sndR = 0;

// debut de chaque operation, verrou tenu : place, temps, sommet du tas, file du son
void pre() {
	if (g_stopped) return;
	if (g_pos + kMargin > g_segWords) nextSeg();
	const uint32_t ms = (uint32_t)timer_ms_gettime64();
	const uint32_t top = (uint32_t)(uintptr_t)sbrk(0);
	if (ms != g_lastMs || top != g_lastTop) {
		g_lastMs = ms; g_lastTop = top;
		put2((kTime << 28) | (ms & 0x0fffffff), top);
	}
	while (g_sndR != g_sndW) {
		const uint32_t i = g_sndR % 32;
		put2((kSound << 28) | (g_sndQ[i][0] & 0x0fffffff), g_sndQ[i][1]);
		g_sndR++;
	}
	if (g_lost != g_lostLogged) {
		const uint32_t l = g_lost;
		put2((kLost << 28) | ((l - g_lostLogged) & 0x0fffffff), 0);
		g_lostLogged = l;
	}
}

inline bool lock() {
	if (irq_inside_int()) return mutex_trylock(&g_mx) == 0;
	mutex_lock(&g_mx);
	return true;
}
inline void unlock(bool l) { if (l) mutex_unlock(&g_mx); }

inline void evAlloc(void *p, uint32_t caller) {
	const uint32_t cs = (uint32_t)chunkOf(p);
	put2((kAlloc << 28) | (tid() << 21) | off3(p), ((cs >> 3) << 12) | cidx(caller));
}
inline void evFree(void *p, uint32_t cs) {
	put2((kFree << 28) | (tid() << 21) | off3(p), (cs >> 3) << 12);
}
inline void evStall(uint32_t us, uint32_t op) { put2((kStall << 28) | (us & 0x0fffffff), (tid() << 8) | op); }

void *tMalloc(size_t n, uint32_t caller) {
	const bool l = lock();
	pre();
	const uint64_t t0 = timer_us_gettime64();
	void *p = __real_malloc(n);
	const uint32_t us = (uint32_t)(timer_us_gettime64() - t0);
	if (p) { liveAdd(chunkOf(p)); evAlloc(p, caller); }
	else put2((kFail << 28) | (tid() << 21) | cidx(caller), (uint32_t)n);
	if (us >= kStallUs) evStall(us, 0);
	unlock(l);
	return p;
}

void tFree(void *p) {
	const bool l = lock();
	pre();
	const uint32_t cs = (uint32_t)chunkOf(p);
	liveAdd(-(int32_t)cs);
	const uint64_t t0 = timer_us_gettime64();
	__real_free(p);
	const uint32_t us = (uint32_t)(timer_us_gettime64() - t0);
	evFree(p, cs);
	if (us >= kStallUs) evStall(us, 1);
	unlock(l);
}

void *tRealloc(void *p, size_t n, uint32_t caller) {
	const bool l = lock();
	pre();
	const uint32_t old = p ? (uint32_t)chunkOf(p) : 0;
	const uint64_t t0 = timer_us_gettime64();
	void *q = __real_realloc(p, n);
	const uint32_t us = (uint32_t)(timer_us_gettime64() - t0);
	if (q) {
		liveAdd((int32_t)chunkOf(q) - (int32_t)old);
		if (p) evFree(p, old); // realloc = liberation de l'ancien bloc + nouveau bloc (souvent a la meme adresse)
		evAlloc(q, caller);
	} else {
		put2((kFail << 28) | (tid() << 21) | cidx(caller), (uint32_t)n);
	}
	if (us >= kStallUs) evStall(us, 2);
	unlock(l);
	return q;
}

void evLend(size_t n) {
	if (!g_on) return;
	put2((kLend << 28) | (tid() << 21), (uint32_t)n);
}
} // namespace ht

