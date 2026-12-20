// Zone Lua (01/12) : les blocs de l'interpreteur Lua (tables, chaines, fonctions, fermetures...) ne sont plus pris
// dans le tas general mais dans des zones de 256 Ko qui leur sont reservees (inclus par dc_heap.cpp).
//
// Pourquoi : le tas morcele venait du melange de dizaines de milliers de petits objets Lua durables avec les tampons
// temporaires du moteur (textures, fichiers, sections de sauvegarde) : une fois ces tampons rendus, les objets Lua
// restes en place decoupaient la RAM libre en trous de quelques Ko (journal du 01/12 : 2,8 Mo libres, plus grand
// trou 104 Ko ; 21 000 blocs de 64 octets au plus). Ici les trous laisses par Lua ne servent qu'a Lua, et le tas
// general garde de grandes plages. Au chargement d'une partie, l'ancien etat Lua est entierement rendu
// (lua_close) : ses zones se vident d'un coup et retournent au tas, sans trou.
//
// Allocateur dans une zone : blocs a la dlmalloc (taille + bits "pris" / "precedent pris", 4 octets de surcout,
// alignement 8, fusion immediate des voisins libres), listes de blocs libres par taille (exactes jusqu'a 504 octets,
// puis 8 sous-classes par puissance de 2, recherche par carte de bits). Les demandes de plus de 16 Ko vont au tas
// general. Une zone entierement libre est rendue au tas s'il reste assez de place libre dans les autres zones.
// free / realloc (dc_heap.cpp) reconnaissent les blocs d'une zone a leur adresse : tout le code peut les rendre.
namespace lz {
const uint32_t kRegion = 128 * 1024;   // taille d'une zone (journal du 01/12 : 256 Ko gardaient trop de place)
const uint32_t kMaxRequest = 16 * 1024; // au-dela : tas general
const uint32_t kKeepFree = 32 * 1024;  // zone vide gardee tant que les autres ont moins que cela de libre
const uint32_t PINUSE = 1, CINUSE = 2, FLAGS = 7;
enum { kMaxRegions = 64, kSmallBins = 64, kBins = kSmallBins + 10 * 8 };

struct Region { uint32_t start, end, bytes; void *mem; };
Region g_reg[kMaxRegions];
int g_nreg = 0;
uint32_t g_lo = 0xffffffffu, g_hi = 0;
uint32_t g_bins[kBins];        // premier bloc libre de chaque classe (adresse), 0 = vide
uint32_t g_map[(kBins + 31) / 32];
uint32_t g_used = 0, g_free = 0, g_regBytes = 0, g_peakRegBytes = 0;
uint32_t g_allocs = 0, g_bigToHeap = 0, g_fallback = 0, g_grow = 0, g_release = 0, g_lent = 0, g_lentBytes = 0;
mutex_t g_zmx = MUTEX_INITIALIZER;

inline uint32_t &W(uint32_t a) { return *(uint32_t *)a; }
inline uint32_t headOf(uint32_t b) { return W(b + 4); }
inline uint32_t sizeOfB(uint32_t b) { return W(b + 4) & ~FLAGS; }
inline uint32_t &fd(uint32_t b) { return W(b + 8); }
inline uint32_t &bk(uint32_t b) { return W(b + 12); }

inline uint32_t binOf(uint32_t size) { // classe contenant cette taille (arrondi vers le bas)
	if (size < 512) return size >> 3;
	const uint32_t fl = 31 - __builtin_clz(size); // 9..18
	const uint32_t sl = (size >> (fl - 3)) & 7;
	uint32_t i = kSmallBins + (fl - 9) * 8 + sl;
	return i < kBins ? i : kBins - 1;
}
inline uint32_t binUp(uint32_t size) { // premiere classe dont tous les blocs ont au moins cette taille
	if (size < 512) return size >> 3;
	const uint32_t fl = 31 - __builtin_clz(size);
	return binOf(size + (1u << (fl - 3)) - 1);
}

void binInsert(uint32_t b, uint32_t size) {
	const uint32_t i = binOf(size);
	const uint32_t h = g_bins[i];
	fd(b) = h; bk(b) = 0;
	if (h) bk(h) = b;
	g_bins[i] = b;
	g_map[i >> 5] |= 1u << (i & 31);
	g_free += size;
}
void binRemove(uint32_t b, uint32_t size) {
	const uint32_t i = binOf(size);
	const uint32_t f = fd(b), k = bk(b);
	if (k) fd(k) = f; else g_bins[i] = f;
	if (f) bk(f) = k;
	if (!g_bins[i]) g_map[i >> 5] &= ~(1u << (i & 31));
	g_free -= size;
}
int firstBinFrom(uint32_t i) {
	for (uint32_t w = i >> 5; w < (kBins + 31) / 32; w++) {
		uint32_t m = g_map[w];
		if (w == (i >> 5)) m &= ~0u << (i & 31);
		if (m) return (int)(w * 32 + __builtin_ctz(m));
	}
	return -1;
}

inline int regionOf(uint32_t a) {
	if (a < g_lo || a >= g_hi) return -1;
	for (int r = 0; r < g_nreg; r++)
		if (a >= g_reg[r].start && a < g_reg[r].end) return r;
	return -1;
}
void bounds() {
	g_lo = 0xffffffffu; g_hi = 0;
	for (int r = 0; r < g_nreg; r++) {
		if (g_reg[r].start < g_lo) g_lo = g_reg[r].start;
		if (g_reg[r].end > g_hi) g_hi = g_reg[r].end;
	}
}

// nouvelle zone (tas general) : 256 Ko, sinon 128, 64, 32 Ko si le tas est morcele
uint32_t g_growFailAt = 0, g_growFails = 0;
bool grow(uint32_t need) {
	if (g_nreg >= kMaxRegions) return false;
	// journal du 01/12 : tas plein pendant le rejeu -> 3 essais refuses (128, 64, 32 Ko) a chaque bloc Lua (2 800 refus).
	// Apres un echec, pas de nouvel essai pendant 20 ms (les blocs vont au tas general ou a la reserve).
	const uint32_t now = (uint32_t)timer_ms_gettime64();
	if (g_growFailAt && now - g_growFailAt < 20) return false;
	for (uint32_t sz = kRegion; sz >= 32 * 1024 && sz >= need + 64; sz /= 2) {
		void *m = rMalloc(sz, kCallLuaZone);
		if (!m) continue;
		uint32_t s = ((uint32_t)(uintptr_t)m + 7) & ~7u;
		const uint32_t e = ((uint32_t)(uintptr_t)m + sz) & ~7u;
		// bloc unique libre de s a e - 8 ; e - 8 : borne de fin (bloc "pris" de taille 0, jamais fusionne)
		const uint32_t size = e - 8 - s;
		W(s) = 0;
		W(s + 4) = size | PINUSE;
		W(e - 8) = size;                // taille du bloc libre precedent
		W(e - 4) = CINUSE;              // borne : prise, precedent libre
		g_reg[g_nreg].start = s;
		g_reg[g_nreg].end = e;
		g_reg[g_nreg].bytes = sz;
		g_reg[g_nreg].mem = m;
		g_nreg++;
		bounds();
		binInsert(s, size);
		g_regBytes += sz;
		if (g_regBytes > g_peakRegBytes) g_peakRegBytes = g_regBytes;
		g_grow++;
		g_growFailAt = 0;
		return true;
	}
	g_growFailAt = now ? now : 1;
	g_growFails++;
	return false;
}

void release(int r) {
	void *m = g_reg[r].mem;
	g_regBytes -= g_reg[r].bytes;
	g_reg[r] = g_reg[--g_nreg];
	bounds();
	g_release++;
	rFree(m);
}

// bloc libre b (taille size) : decoupe pour n octets ; renvoie le bloc pris
uint32_t carve(uint32_t b, uint32_t bsize, uint32_t size) {
	binRemove(b, bsize);
	const uint32_t rem = bsize - size;
	const uint32_t pflag = headOf(b) & PINUSE;
	if (rem >= 16) {
		W(b + 4) = size | pflag | CINUSE;
		const uint32_t r = b + size;
		W(r + 4) = rem | PINUSE;
		W(r + rem) = rem;            // pied du reste libre (prev_size du suivant)
		binInsert(r, rem);
	} else {
		size = bsize;
		W(b + 4) = size | pflag | CINUSE;
		W(b + size + 4) |= PINUSE;
	}
	g_used += size;
	return b;
}

uint32_t allocBlock(uint32_t size) {
	// classe de la taille : quelques blocs essayes (meilleur ajustement), puis la premiere classe sure
	const uint32_t i0 = binOf(size);
	if (g_bins[i0]) {
		uint32_t b = g_bins[i0];
		for (int k = 0; b && k < 8; k++, b = fd(b))
			if (sizeOfB(b) >= size) return carve(b, sizeOfB(b), size);
	}
	const int i = firstBinFrom(binUp(size) > i0 ? binUp(size) : i0 + 1);
	if (i < 0) return 0;
	const uint32_t b = g_bins[i];
	return carve(b, sizeOfB(b), size);
}

void freeBlock(uint32_t b) {
	uint32_t size = sizeOfB(b);
	g_used -= size;
	uint32_t h = headOf(b);
	if (!(h & PINUSE)) { // fusion avec le precedent
		const uint32_t ps = W(b);
		b -= ps;
		binRemove(b, ps);
		size += ps;
		h = headOf(b);
	}
	const uint32_t nx = b + size;
	const uint32_t nh = headOf(nx);
	if (!(nh & CINUSE)) { // fusion avec le suivant
		const uint32_t ns = nh & ~FLAGS;
		binRemove(nx, ns);
		size += ns;
	}
	W(b + 4) = size | (h & PINUSE);
	W(b + size) = size;
	W(b + size + 4) &= ~PINUSE;
	// zone entierement libre : rendue au tas si les autres zones gardent assez de place libre
	const int r = regionOf(b);
	if (r >= 0 && b == g_reg[r].start && b + size == g_reg[r].end - 8 && g_free >= kKeepFree) {
		release(r);
		return;
	}
	binInsert(b, size);
}

inline uint32_t reqSize(size_t n) { uint32_t s = (uint32_t)((n + 4 + 7) & ~(size_t)7); return s < 16 ? 16 : s; }

// Place libre des zones pretee au reste du jeu quand le tas general refuse (journal du 01/12 : 2,5 Mo libres dans
// les zones mais tampons de voix de 16 Ko et police de 40 Ko refuses, tas general a 900 Ko) : sans nouvelle zone.
void *tryAlloc(size_t n) {
	if (n > 0x7fffffffu - 16) return nullptr;
	mutex_lock(&g_zmx);
	const uint32_t b = allocBlock(reqSize(n));
	if (b) { g_lent++; g_lentBytes += sizeOfB(b); }
	mutex_unlock(&g_zmx);
	return b ? (void *)(uintptr_t)(b + 8) : nullptr;
}
} // namespace lz
