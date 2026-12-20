// Zone Lua : fonctions appelees par lmem.cpp (patch luazone) ; incluses par dc_heap.cpp apres allocFrom / freeIt.

// Journal 004 du 09/12 (Jambalaya -> maison de Stan) : "lua: not enough memory" en creant les ~140 acteurs des
// lumieres (sta.lua create_lights), avec 2,7 Mo libres : tas morcele, un gros bloc Lua (> 16 Ko, vecteur d'une table
// agrandie) refuse -> erreur Lua au milieu du changement de decor, puis plus rien ne repondait (musique continue).
// Lua n'avait pas le dernier recours de malloc : la geometrie des modeles des acteurs restes dans d'autres decors est
// rendue (dc_try_evict, fil principal seulement), puis nouvel essai. Chaque refus est ecrit au journal.
extern "C" int dc_try_evict(void);
extern "C" size_t dc_heap_free_bytes();
extern "C" void dcOomEngineRelease();   // gfx_pvr.cpp
void dc_heap_report(int top);           // dc_heap.cpp (plus bas)
extern "C" size_t dcIoReleasePagesTry(); // stubs.cpp
static void *dcLuaRetry(size_t n, uint32_t caller) {
	const size_t f0 = dc_heap_free_bytes();
	void *p = nullptr;
	int evicted = 0;
	if (dc_try_evict()) {
		evicted = 1;
		p = allocFrom(n, caller);
	}
	if (!p && dcIoReleasePagesTry()) { // 12/12 : puis pages du cache disque
		p = allocFrom(n, caller);
		if (p) evicted = 2;
	}
	static unsigned logs = 0;
	if (logs < 30) {
		logs++;
		fprintf(stderr, "LUA RAM : demande de %u octets refusee (%u Ko libres) ; modeles hors decor %s -> %s (%u Ko libres)\n",
			(unsigned)n, (unsigned)(f0 / 1024), evicted == 2 ? "rendus, puis cache disque" : evicted ? "rendus" : "rien a rendre", p ? "obtenue" : "TOUJOURS REFUSEE",
			(unsigned)(dc_heap_free_bytes() / 1024));
	}
	// 13/12 (journaux 019 / 020, partie du village chargee depuis l'ecran titre) : refus definitif = "lua: not enough
	// memory" et arret ; avant, aucun detail sur qui tenait la RAM. Rapport du tas par appelant, une fois.
	static bool reported = false;
	if (!p && !reported) {
		reported = true;
		dc_heap_report(30);
	}
	return p;
}
extern "C" void *dc_lua_alloc(size_t n) {
	const uint32_t caller = (uint32_t)(uintptr_t)__builtin_return_address(0);
	if (n > lz::kMaxRequest) { // gros bloc : tas general (qui se replie sur la place libre des zones)
		lz::g_bigToHeap++;
		void *p = allocFrom(n, caller);
		return p ? p : dcLuaRetry(n, caller);
	}
	const uint32_t size = lz::reqSize(n);
	mutex_lock(&lz::g_zmx);
	uint32_t b = lz::allocBlock(size);
	if (!b && lz::grow(size)) b = lz::allocBlock(size);
	if (b) lz::g_allocs++;
	mutex_unlock(&lz::g_zmx);
	if (b) return (void *)(uintptr_t)(b + 8);
	lz::g_fallback++; // pas de zone possible (tas plein ou morcele) : tas general (et reserve de la sauvegarde)
	void *p = allocFrom(n, caller);
	return p ? p : dcLuaRetry(n, caller);
}

extern "C" void *dc_lua_realloc(void *p, size_t n) {
	if (!p) return dc_lua_alloc(n);
	if (!n) { freeIt(p); return nullptr; }
	const uint32_t a = (uint32_t)(uintptr_t)p;
	if (lz::regionOf(a) < 0) { // bloc du tas general (gros bloc, ou pris avant la zone) : il peut entrer dans la zone
		if (n <= lz::kMaxRequest) {
			void *q = dc_lua_alloc(n);
			if (!q) return nullptr;
			const size_t old = sizeOf(p);
			memcpy(q, p, old < n ? old : n);
			freeIt(p);
			return q;
		}
		void *q = __wrap_realloc(p, n);
		if (q) return q;
		q = dcLuaRetry(n, (uint32_t)(uintptr_t)__builtin_return_address(0)); // le bloc d'origine reste valide
		if (!q) return nullptr;
		const size_t old = sizeOf(p);
		memcpy(q, p, old < n ? old : n);
		freeIt(p);
		return q;
	}
	const uint32_t b = a - 8;
	const uint32_t size = lz::reqSize(n);
	mutex_lock(&lz::g_zmx);
	const uint32_t bsize = lz::sizeOfB(b);
	if (size <= bsize && n <= lz::kMaxRequest) {
		const uint32_t rem = bsize - size;
		if (rem >= 32) { // reduction : la fin est rendue (fusionnee avec le voisin libre)
			const uint32_t flags = lz::headOf(b) & lz::FLAGS;
			lz::W(b + 4) = size | flags;
			const uint32_t r = b + size;
			lz::W(r + 4) = rem | lz::PINUSE | lz::CINUSE;
			lz::freeBlock(r);
		}
		mutex_unlock(&lz::g_zmx);
		return p;
	}
	// agrandissement sur place si le bloc suivant est libre et assez grand
	if (n <= lz::kMaxRequest) {
		const uint32_t nx = b + bsize;
		const uint32_t nh = lz::headOf(nx);
		if (!(nh & lz::CINUSE) && bsize + (nh & ~lz::FLAGS) >= size) {
			const uint32_t ns = nh & ~lz::FLAGS;
			lz::binRemove(nx, ns);
			const uint32_t tot = bsize + ns;
			const uint32_t flags = lz::headOf(b) & lz::PINUSE;
			const uint32_t rem = tot - size;
			if (rem >= 16) {
				lz::W(b + 4) = size | flags | lz::CINUSE;
				const uint32_t r = b + size;
				lz::W(r + 4) = rem | lz::PINUSE;
				lz::W(r + rem) = rem;
				lz::binInsert(r, rem);
				lz::g_used += size - bsize;
			} else {
				lz::W(b + 4) = tot | flags | lz::CINUSE;
				lz::W(b + tot + 4) |= lz::PINUSE;
				lz::g_used += tot - bsize;
			}
			mutex_unlock(&lz::g_zmx);
			return p;
		}
	}
	mutex_unlock(&lz::g_zmx);
	void *q = dc_lua_alloc(n);
	if (!q) return nullptr;
	memcpy(q, p, bsize - 4 < n ? bsize - 4 : n);
	freeIt(p);
	return q;
}

// Journal (toutes les 10 s, dc_heap_tick) : etat des zones Lua
static void dcLuaZoneLog() {
	static uint32_t lastRegs = 0xffffffffu, lastUsed = 0;
	mutex_lock(&lz::g_zmx);
	const uint32_t regs = lz::g_nreg, bytes = lz::g_regBytes, used = lz::g_used, fr = lz::g_free, peak = lz::g_peakRegBytes;
	uint32_t big = 0;
	for (int i = lz::kBins - 1; i >= 0 && !big; i--)
		for (uint32_t b = lz::g_bins[i]; b; b = lz::fd(b)) if (lz::sizeOfB(b) > big) big = lz::sizeOfB(b);
	const uint32_t grow = lz::g_grow, rel = lz::g_release, fb = lz::g_fallback, bigh = lz::g_bigToHeap, lent = lz::g_lent;
	mutex_unlock(&lz::g_zmx);
	static uint32_t lastLent = 0;
	if (regs == lastRegs && lent == lastLent && (used > lastUsed ? used - lastUsed : lastUsed - used) < 64 * 1024) return;
	lastLent = lent;
	lastRegs = regs; lastUsed = used;
	fprintf(stderr, "LUAZONE %u zones (%u Ko, max %u Ko) : %u Ko pris, %u Ko libres (plus grand %u Ko) ; %u zones prises, %u rendues ; "
		"%u gros blocs au tas, %u replis sur le tas ; %u blocs du jeu (%u Ko) pris dans les zones quand le tas refusait\n",
		(unsigned)regs, (unsigned)(bytes / 1024), (unsigned)(peak / 1024), (unsigned)(used / 1024), (unsigned)(fr / 1024),
		(unsigned)(big / 1024), (unsigned)grow, (unsigned)rel, (unsigned)bigh, (unsigned)fb, (unsigned)lz::g_lent,
		(unsigned)(lz::g_lentBytes / 1024));
}


// patch luacensus (lsave.cpp) : place prise dans les zones Lua
extern "C" uint32_t dc_lua_zone_used() { return lz::g_used; }
