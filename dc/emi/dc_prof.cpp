// Profileur a echantillonnage : un fil lit toutes les ~10 ms le PC sauvegarde du fil principal (preempte)
// et affiche les adresses les plus frequentes toutes les 6 s ("PROF"). tools/dc_prof.py les resout en noms de fonctions.
#define FORBIDDEN_SYMBOL_ALLOW_ALL
#include <kos.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "dc_prof.h"

static kthread_t *g_main = nullptr;
enum { kShift = 7, kBuckets = (4 * 1024 * 1024) >> kShift };
static uint32_t g_hist[kBuckets];
static uint32_t g_other = 0, g_total = 0;
// SH4 : PR = adresse de retour. Quand le PC est dans memcpy/memset (fonctions feuilles), PR donne l'appelant.
enum { kCallers = 64 };
static uint32_t g_callPc[kCallers], g_callN[kCallers], g_callTotal = 0;
static void noteCaller(uint32_t pr) {
	g_callTotal++;
	for (int i = 0; i < kCallers; i++) {
		if (g_callPc[i] == pr) { g_callN[i]++; return; }
		if (!g_callN[i]) { g_callPc[i] = pr; g_callN[i] = 1; return; }
	}
}

// Adresses exactes (table de hachage) : tools/dc_prof.py en tire un profil par ligne de source (lignes PROFPC).
enum { kPcSlots = 2048 };
static uint32_t g_pcAddr[kPcSlots], g_pcN[kPcSlots];
static void notePc(uint32_t pc) {
	uint32_t h = (pc >> 1) * 2654435761u >> 21;
	for (int i = 0; i < 16; i++, h = (h + 1) & (kPcSlots - 1)) {
		if (g_pcAddr[h] == pc) { g_pcN[h]++; return; }
		if (!g_pcN[h]) { g_pcAddr[h] = pc; g_pcN[h] = 1; return; }
	}
}
static void dumpPcs() {
	char line[200];
	int len = 0, n = 0;
	for (int i = 0; i < kPcSlots; i++) {
		if (g_pcN[i] < 2) continue;
		len += snprintf(line + len, sizeof line - len, " %x:%u", (unsigned)(g_pcAddr[i] - 0x8c000000u), (unsigned)g_pcN[i]);
		if (++n == 12) { fprintf(stderr, "PROFPC%s\n", line); len = 0; n = 0; }
	}
	if (n) fprintf(stderr, "PROFPC%s\n", line);
	memset(g_pcAddr, 0, sizeof g_pcAddr); memset(g_pcN, 0, sizeof g_pcN);
}

// Patch moteur (log 033 : la phase "moteur" pese 13-16 ms par image au bar, plus que tout le rendu des modeles, sans
// profil a part) : adresses exactes des echantillons pris hors rendu (entre endFrame et le debut de l'image suivante,
// meme decoupage que les compteurs PMU), lignes PROFENG au format PROFPC.
extern "C" { volatile int g_dcInRender = 0; }
enum { kEngSlots = 2048 };
static uint32_t g_engAddr[kEngSlots], g_engN[kEngSlots], g_engTotal = 0;
static void noteEng(uint32_t pc) {
	g_engTotal++;
	uint32_t h = (pc >> 1) * 2654435761u >> 21;
	for (int i = 0; i < 16; i++, h = (h + 1) & (kEngSlots - 1)) {
		if (g_engAddr[h] == pc) { g_engN[h]++; return; }
		if (!g_engN[h]) { g_engAddr[h] = pc; g_engN[h] = 1; return; }
	}
}
static void dumpEng() {
	if (!g_engTotal) return;
	fprintf(stderr, "PROFENG %u echantillons hors rendu\n", g_engTotal);
	char line[200];
	int len = 0, n = 0;
	for (int i = 0; i < kEngSlots; i++) {
		if (g_engN[i] < 2) continue;
		len += snprintf(line + len, sizeof line - len, " %x:%u", (unsigned)(g_engAddr[i] - 0x8c000000u), (unsigned)g_engN[i]);
		if (++n == 12) { fprintf(stderr, "PROFENG%s\n", line); len = 0; n = 0; }
	}
	if (n) fprintf(stderr, "PROFENG%s\n", line);
	memset(g_engAddr, 0, sizeof g_engAddr); memset(g_engN, 0, sizeof g_engN); g_engTotal = 0;
}

// Fil de fond (decodage des videos) : PC sauvegarde quand il travaille (preempte ou en attente du processeur ; il ne
// tourne jamais pendant que ce fil-ci tourne). Table d'adresses exactes a part, plus petite.
static kthread_t *volatile g_bg = nullptr;
static volatile int *volatile g_bgBusy = nullptr;
enum { kBgSlots = 1024 };
static uint32_t g_bgAddr[kBgSlots], g_bgN[kBgSlots], g_bgTotal = 0, g_bgOther = 0;
static void noteBg(uint32_t pc) {
	uint32_t h = (pc >> 1) * 2654435761u >> 22;
	for (int i = 0; i < 16; i++, h = (h + 1) & (kBgSlots - 1)) {
		if (g_bgAddr[h] == pc) { g_bgN[h]++; return; }
		if (!g_bgN[h]) { g_bgAddr[h] = pc; g_bgN[h] = 1; return; }
	}
	g_bgOther++;
}
static void dumpBg() {
	if (!g_bgTotal) return;
	fprintf(stderr, "PROFBG fil de decodage : %u echantillons au travail (%u non classes)\n", g_bgTotal, g_bgOther);
	// blocs de 128 octets les plus chauds (meme decoupage que les lignes PROF)
	for (int k = 0; k < 10; k++) {
		uint32_t bestBlk = 0, bestN = 0;
		for (int i = 0; i < kBgSlots; i++) {
			if (!g_bgN[i]) continue;
			const uint32_t blk = g_bgAddr[i] >> kShift;
			uint32_t n = 0;
			for (int j = 0; j < kBgSlots; j++) if (g_bgN[j] && (g_bgAddr[j] >> kShift) == blk) n += g_bgN[j];
			if (n > bestN) { bestN = n; bestBlk = blk; }
		}
		if (!bestN) break;
		fprintf(stderr, "PROFBG %5.1f%% %08x\n", 100.0 * bestN / g_bgTotal, bestBlk << kShift);
		for (int j = 0; j < kBgSlots; j++) if (g_bgN[j] && (g_bgAddr[j] >> kShift) == bestBlk) { g_bgN[j] |= 0x80000000u; }
		for (int j = 0; j < kBgSlots; j++) if (g_bgN[j] & 0x80000000u) g_bgN[j] = 0; // deja affiche
	}
	memset(g_bgAddr, 0, sizeof g_bgAddr); memset(g_bgN, 0, sizeof g_bgN);
	g_bgTotal = g_bgOther = 0;
}
// adresses exactes du fil de fond, au format des lignes PROFPC (pour tools/dc_prof.py)
static uint32_t g_bgPcSave[kBgSlots], g_bgNSave[kBgSlots];

// Images lentes : les derniers echantillons du fil principal (instant, PC, PR, mots de la pile qui ressemblent a des
// adresses de retour) sont gardes dans un anneau ; pvr_hal_kos.cpp appelle dc_prof_slow() a chaque IMAGE LENTE due
// aux scripts ou aux touches, qui ecrit ceux de l'image (lignes PROFSLOW, a resoudre avec addr2line).
enum { kSlowRing = 128, kSlowStack = 6 };
struct SlowSample { uint32_t t, pc, pr, st[kSlowStack]; };
static SlowSample g_slow[kSlowRing];
static volatile uint32_t g_slowPos = 0;
static void noteSlow(uint32_t pc) {
	SlowSample &s = g_slow[g_slowPos % kSlowRing];
	s.t = (uint32_t)timer_ms_gettime64();
	s.pc = pc;
	s.pr = (uint32_t)g_main->context.pr;
	int n = 0;
	const uint32_t *sp = (const uint32_t *)(uintptr_t)g_main->context.r[15];
	if (((uintptr_t)sp & 3) == 0 && (uintptr_t)sp >= 0x8c000000u && (uintptr_t)sp < 0x8d000000u - 256)
		for (int i = 0; i < 48 && n < kSlowStack; i++) {
			const uint32_t w = sp[i];
			if (!(w & 1) && w > 0x8c010000u && w < 0x8c000000u + (4u << 20) && w != s.pr) s.st[n++] = w;
		}
	while (n < kSlowStack) s.st[n++] = 0;
	g_slowPos++;
}
// Attentes du fil principal (log 030 : genwait_wait 5.6 % -> 9.3 % des echantillons au bar, sans savoir qui attend) :
// pour les echantillons dans genwait_wait ou thd_poll, les 3 premieres adresses de retour de la pile sont comptees
// (lignes PROFWAIT, a resoudre comme PROFSLOW). Symboles pris par leur nom d'assembleur (pas de prototype a suivre).
extern "C" char g_symGenwait __asm__("_genwait_wait");
extern "C" char g_symThdPoll __asm__("_thd_poll");
enum { kWaitSlots = 24 };
static uint32_t g_waitKey[kWaitSlots][4], g_waitN[kWaitSlots], g_waitTotal = 0;
static void noteWait(uint32_t pc) {
	const uint32_t gw = (uint32_t)(uintptr_t)&g_symGenwait, tp = (uint32_t)(uintptr_t)&g_symThdPoll;
	const bool inPoll = pc >= tp && pc < tp + 0x120;
	if (!inPoll && !(pc >= gw && pc < gw + 0x200)) return;
	const SlowSample &s = g_slow[(g_slowPos - 1) % kSlowRing];
	const uint32_t k[4] = { inPoll ? 1u : 0u, s.st[0], s.st[1], s.st[2] };
	g_waitTotal++;
	for (int i = 0; i < kWaitSlots; i++) {
		if (g_waitN[i] && !memcmp(g_waitKey[i], k, sizeof k)) { g_waitN[i]++; return; }
		if (!g_waitN[i]) { memcpy(g_waitKey[i], k, sizeof k); g_waitN[i] = 1; return; }
	}
}
extern "C" void dc_heap_dump_calls(); // dc_heap.cpp : appelants de malloc/new les plus frequents (lignes PROFALLOC)
static void dumpWait() {
	if (!g_waitTotal) return;
	fprintf(stderr, "PROFWAIT %u echantillons en attente (genwait_wait / thd_poll), appelants :\n", g_waitTotal);
	for (int k = 0; k < 8; k++) {
		int bi = -1;
		for (int i = 0; i < kWaitSlots; i++) if (g_waitN[i] && (bi < 0 || g_waitN[i] > g_waitN[bi])) bi = i;
		if (bi < 0) break;
		fprintf(stderr, "PROFWAIT %5.1f%% %s", 100.0 * g_waitN[bi] / g_waitTotal, g_waitKey[bi][0] ? "poll" : "genwait");
		for (int j = 1; j < 4 && g_waitKey[bi][j]; j++) fprintf(stderr, " %x", (unsigned)(g_waitKey[bi][j] - 0x8c000000u));
		fprintf(stderr, "\n");
		g_waitN[bi] = 0;
	}
	memset(g_waitKey, 0, sizeof g_waitKey); memset(g_waitN, 0, sizeof g_waitN); g_waitTotal = 0;
}

void dc_prof_slow(uint64_t t0, uint64_t t1, const char *why) {
	// au plus une image toutes les 10 s : un plafond total (12) etait atteint avant la scene utile (journal du 27/11)
	static uint64_t lastDump = 0;
	if (!g_main || (lastDump && t1 - lastDump < 10000)) return;
	lastDump = t1;
	const uint32_t end = g_slowPos;
	int shown = 0;
	fprintf(stderr, "PROFSLOW image lente (%s) : %u ms, echantillons pc/pr/pile\n", why, (unsigned)(t1 - t0));
	for (uint32_t k = end > kSlowRing ? end - kSlowRing : 0; k < end; k++) {
		const SlowSample &s = g_slow[k % kSlowRing];
		if (s.t < (uint32_t)t0 || s.t > (uint32_t)t1) continue;
		fprintf(stderr, "PROFSLOW %x %x", (unsigned)(s.pc - 0x8c000000u), (unsigned)(s.pr - 0x8c000000u));
		for (int i = 0; i < kSlowStack && s.st[i]; i++) fprintf(stderr, " %x", (unsigned)(s.st[i] - 0x8c000000u));
		fprintf(stderr, "\n");
		shown++;
	}
	if (!shown) fprintf(stderr, "PROFSLOW (aucun echantillon)\n");
}

void dc_prof_bg(void *thread, volatile int *busy) {
	g_bgBusy = busy;
	g_bg = (kthread_t *)thread;
}

static void *profThread(void *) {
	uint64_t last = timer_ms_gettime64();
	for (;;) {
		thd_sleep(10);
		const uint32_t pc = (uint32_t)g_main->context.pc;
		{
			const uint32_t mc = (uint32_t)(uintptr_t)&memcpy, ms = (uint32_t)(uintptr_t)&memset;
			if ((pc >= mc && pc < mc + 0x300) || (pc >= ms && pc < ms + 0x200)) noteCaller((uint32_t)g_main->context.pr);
		}
		if (g_bg && g_bgBusy && *g_bgBusy) {
			const uint32_t bpc = (uint32_t)g_bg->context.pc;
			g_bgTotal++;
			if (bpc >= 0x8c000000u && bpc < 0x8c000000u + (4u << 20)) noteBg(bpc); else g_bgOther++;
		}
		g_total++;
		noteSlow(pc);
		noteWait(pc);
		const uint32_t off = pc - 0x8c000000u;
		if (pc >= 0x8c000000u && (off >> kShift) < kBuckets) {
			g_hist[off >> kShift]++; notePc(pc);
			if (!g_dcInRender) noteEng(pc);
		}
		else g_other++;
		const uint64_t now = timer_ms_gettime64();
#ifdef EMI_QUIET
		if (false) {
#else
		if (now - last >= 15000) {
#endif
			last = now;
			fprintf(stderr, "PROF total %u echantillons, hors code %u\n", g_total, g_other);
			for (int k = 0; k < 14; k++) {
				uint32_t best = 0, bi = 0;
				for (uint32_t i = 0; i < kBuckets; i++) if (g_hist[i] > best) { best = g_hist[i]; bi = i; }
				if (!best) break;
				fprintf(stderr, "PROF %5.1f%% %08x\n", 100.0 * best / g_total, 0x8c000000u + (bi << kShift));
				g_hist[bi] = 0;
			}
			if (g_callTotal) {
				fprintf(stderr, "PROFCALL %u echantillons dans memcpy/memset\n", g_callTotal);
				for (int k = 0; k < 6; k++) {
					int bi = -1;
					for (int i = 0; i < kCallers; i++) if (g_callN[i] && (bi < 0 || g_callN[i] > g_callN[bi])) bi = i;
					if (bi < 0) break;
					fprintf(stderr, "PROFCALL %5.1f%% %08x\n", 100.0 * g_callN[bi] / g_callTotal, g_callPc[bi]);
					g_callN[bi] = 0;
				}
				memset(g_callPc, 0, sizeof g_callPc); memset(g_callN, 0, sizeof g_callN); g_callTotal = 0;
			}
			dumpPcs();
			dumpWait();
			dc_heap_dump_calls();
			dumpEng();
			if (g_bgTotal) { // adresses exactes du fil de fond (copie : dumpBg vide la table)
				memcpy(g_bgPcSave, g_bgAddr, sizeof g_bgAddr); memcpy(g_bgNSave, g_bgN, sizeof g_bgN);
				dumpBg();
				char line[200];
				int len = 0, n = 0;
				for (int i = 0; i < kBgSlots; i++) {
					if (g_bgNSave[i] < 2) continue;
					len += snprintf(line + len, sizeof line - len, " %x:%u", (unsigned)(g_bgPcSave[i] - 0x8c000000u), (unsigned)g_bgNSave[i]);
					if (++n == 12) { fprintf(stderr, "PROFBGPC%s\n", line); len = 0; n = 0; }
				}
				if (n) fprintf(stderr, "PROFBGPC%s\n", line);
			}
			memset(g_hist, 0, sizeof g_hist); g_total = g_other = 0;
			fflush(stderr);
		}
	}
	return nullptr;
}

void dc_prof_start() {
	g_main = thd_get_current();
	thd_create(1, profThread, nullptr);
}
