#include <kos.h>
#include <arch/irq.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <malloc.h>
#include <new>
#include <errno.h>
#include <fcntl.h>
#include <assert.h>
size_t emiHeapFreeBytes(); // stubs.cpp : compteur du tas (mallinfo trop lent apres un chargement)
#if !defined(EMI_NO_SD) && defined(__has_include)
#if __has_include(<dc/sd.h>) && __has_include(<fat/fs_fat.h>)
#include <dc/sd.h>
#include <kos/blockdev.h>
#include <fat/fs_fat.h>
#define EMI_HAVE_SD 1
#endif
#endif

enum { COLS = 52, ROWS = 19 };
static char g_lines[ROWS][COLS + 1];
static int g_count = 0;       // nombre de lignes ecrites (cumule)
static char g_cur[COLS + 1];  // ligne en cours
static int g_curLen = 0;
static bool g_ready = false;

static void draw() {
	if (!g_ready) return;
	memset(vram_s, 0, 640 * 480 * 2);
	int total = g_count < ROWS ? g_count : ROWS;
	for (int i = 0; i < total; i++) {
		int idx = (g_count - total + i) % ROWS;
		bfont_draw_str_ex(vram_s + (8 + i * 24) * 640 + 8, 640, 0xFFFF, 0x0000, 16, 1, g_lines[idx]);
	}
	if (g_curLen) {
		g_cur[g_curLen] = 0;
		bfont_draw_str_ex(vram_s + (8 + total * 24) * 640 + 8, 640, 0xFFFF, 0x0000, 16, 1, g_cur);
	}
}

static void newline() {
	g_cur[g_curLen] = 0;
	strcpy(g_lines[g_count % ROWS], g_cur);
	g_count++;
	g_curLen = 0;
}

void dc_log(const char *msg) {
	if (!g_ready) return;
	for (const char *p = msg; *p; p++) {
		if (*p == '\n') { newline(); continue; }
		if (*p == '\r' || *p == '\t') continue;
		g_cur[g_curLen++] = *p;
		if (g_curLen >= COLS) newline();
	}
	draw();
}

void dc_logf(const char *fmt, ...) {
	char buf[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	dc_log(buf);
}


// ---- Message a l'ecran pendant le jeu (OSD) ----
// dc_osd : texte affiche quelques secondes en bas de l'ecran, par-dessus le jeu (gfx_pvr.cpp le dessine a chaque
// image via dc_osd_bitmap). Avant le PVR (demarrage) : aussi sur la console texte. Copie dans le journal.
enum { kOsdW = 512, kOsdH = 32 };
static uint16_t g_osdPix[kOsdW * kOsdH] __attribute__((aligned(32)));
static volatile unsigned g_osdVer = 0;
static volatile uint64_t g_osdUntil = 0;

void dc_osd(int ms, const char *fmt, ...) {
	char b[96];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(b, sizeof b, fmt, ap);
	va_end(ap);
	fprintf(stderr, "ECRAN : %s\n", b);
	dc_logf("%s\n", b);
	for (int i = 0; i < kOsdW * kOsdH; i++) g_osdPix[i] = 0x0008; // bleu tres sombre
	b[(kOsdW - 16) / 12] = 0; // police 12 px de large
	bfont_draw_str_ex(g_osdPix + 4 * kOsdW + 8, kOsdW, 0xFFE0, 0x0008, 16, 1, b);
	g_osdUntil = timer_ms_gettime64() + (uint64_t)ms;
	g_osdVer++;
}

// gfx_pvr.cpp (symbole faible la-bas) : bitmap 512 x 32 RGB565 si un message est en cours, sinon nullptr
extern "C" const uint16_t *dc_osd_bitmap(unsigned *ver) {
	if (!g_osdVer || timer_ms_gettime64() > g_osdUntil) return nullptr;
	*ver = g_osdVer;
	return g_osdPix;
}

// ---- Jauges de performance a l'ecran (option du menu, dc_menu.lua : global dc_perf) ----
// La HAL (pvr_hal_kos.cpp, fin de chaque image) donne les temps de l'image ; toutes les 500 ms, moyennes et pire
// image sont ecrites dans un bitmap 512 x 128 (3 lignes + une jauge) que gfx_pvr.cpp dessine en haut a gauche.
enum { kPerfW = 512, kPerfH = 128, kPerfRows = 84 };
static uint16_t g_perfPix[kPerfW * kPerfH] __attribute__((aligned(32)));
static volatile unsigned g_perfVer = 0;
static volatile bool g_perfOn = false;
static struct { uint64_t t0; unsigned n, frame, worst, engine, render, lua, act; } g_perfAcc;

extern "C" void dc_perf_set(int on) {
	if (on && !g_perfOn) { memset(&g_perfAcc, 0, sizeof g_perfAcc); dc_logf("JAUGES de performance affichees\n"); }
	g_perfOn = on != 0;
}

static void perfLine(int row, uint16_t fg, const char *txt) {
	char b[48];
	strncpy(b, txt, sizeof b - 1); b[sizeof b - 1] = 0;
	b[(kPerfW - 16) / 12] = 0;
	bfont_draw_str_ex(g_perfPix + (2 + row * 26) * kPerfW + 8, kPerfW, fg, 0x0000, 16, 1, b);
}

// appele a chaque image terminee (ms) : duree totale, moteur (scripts, acteurs...), rendu (soumission au PVR)
extern "C" void dc_perf_frame(unsigned frameMs, unsigned engineMs, unsigned renderMs, unsigned luaMs, unsigned actMs) {
	if (!g_perfOn) return;
	const uint64_t now = timer_ms_gettime64();
	if (!g_perfAcc.t0) { g_perfAcc.t0 = now; return; }
	g_perfAcc.n++;
	g_perfAcc.frame += frameMs; g_perfAcc.engine += engineMs; g_perfAcc.render += renderMs;
	g_perfAcc.lua += luaMs; g_perfAcc.act += actMs;
	if (frameMs > g_perfAcc.worst) g_perfAcc.worst = frameMs;
	const unsigned span = (unsigned)(now - g_perfAcc.t0);
	if (span < 500 || !g_perfAcc.n) return;
	const unsigned n = g_perfAcc.n;
	const unsigned fps10 = n * 10000u / span;
	const unsigned avg = g_perfAcc.frame / n;
	char b[64];
	for (int i = 0; i < kPerfW * kPerfRows; i++) g_perfPix[i] = 0x0000;
	// couleur selon la cadence : vert >= 25 i/s, jaune >= 15, rouge en dessous
	const uint16_t col = fps10 >= 250 ? 0x07E0 : fps10 >= 150 ? 0xFFE0 : 0xF800;
	snprintf(b, sizeof b, "%u.%u i/s  image %u ms  pire %u", fps10 / 10, fps10 % 10, avg, g_perfAcc.worst);
	perfLine(0, col, b);
	snprintf(b, sizeof b, "moteur %u (scr %u act %u) rendu %u", g_perfAcc.engine / n, g_perfAcc.lua / n,
		g_perfAcc.act / n, g_perfAcc.render / n);
	perfLine(1, 0xFFFF, b);
	snprintf(b, sizeof b, "RAM libre %u Ko  VRAM libre %u Ko", (unsigned)(emiHeapFreeBytes() / 1024),
		(unsigned)(pvr_mem_available() / 1024));
	perfLine(2, 0xBDF7, b);
	// jauge : duree moyenne de l'image, 4 px par ms (graduations a 33 et 66 ms : 30 et 15 images/s)
	unsigned w = avg * 4; if (w > kPerfW - 16) w = kPerfW - 16;
	for (int y = 80; y < 84; y++) {
		for (unsigned x = 0; x < w; x++) g_perfPix[y * kPerfW + 8 + x] = col;
		g_perfPix[y * kPerfW + 8 + 133] = 0xFFFF;
		g_perfPix[y * kPerfW + 8 + 266] = 0xFFFF;
	}
	memset(&g_perfAcc, 0, sizeof g_perfAcc);
	g_perfAcc.t0 = now;
	g_perfVer++;
}

// gfx_pvr.cpp (symbole faible) : bitmap 512 x 128 RGB565 (lignes utiles : *rows) si les jauges sont affichees
extern "C" const uint16_t *dc_perf_bitmap(unsigned *ver, int *rows) {
	if (!g_perfOn || !g_perfVer) return nullptr;
	*ver = g_perfVer;
	*rows = kPerfRows;
	return g_perfPix;
}

// ---- Journal en memoire ----
// Sous Flycast, la console serie emulee coute si cher que chaque octet ecrit ralentit tout (craquements du son,
// a-coups), meme ecrit par un fil de basse priorite. stdout et stderr vont donc dans un anneau en memoire (128 Ko,
// les plus anciennes lignes sont ecrasees) qui n'est envoye sur le port serie qu'A LA DEMANDE :
//   gachettes L et R enfoncees + Y : tout le contenu de l'anneau part sur le port serie (log Flycast) ;
//   exception SH4 : l'anneau est vide avant le rapport d'erreur.
// EMI_LOG_LIVE=1 (build.sh) : envoi au fil de l'eau, en basse priorite (ancien comportement, plus lent sous Flycast).
enum { kLogRing = 128 * 1024 };
static char g_logRing[kLogRing];
static volatile uint32_t g_logHead = 0, g_logTail = 0; // head : ecriture, tail : plus ancien octet garde
static volatile uint32_t g_logDropped = 0;             // octets anciens ecrases (mode a la demande) ou perdus
static mutex_t g_logMutex = MUTEX_INITIALIZER;
static bool g_logAsync = false;
// 02/12 : verrou pris avec une limite d'attente (1 s). Un fil bloque qui le garderait n'empeche plus le chien de garde
// d'ecrire et d'envoyer le journal (blocage a la sauvegarde / au chargement sans aucune trace).
// En interruption ou exception, pas de verrou du tout : mutex_lock y declenche l'assertion de KOS (thd_poll :
// !irq_inside_int(), journal du 02/12 ou le rapport d'exception lui-meme finissait en assertion).
static bool logLock() { return !irq_inside_int() && mutex_lock_timed(&g_logMutex, 1000) == 0; }
#ifdef EMI_LOG_LIVE
static const bool kLogLive = true;
#else
static const bool kLogLive = false;
#endif

#ifdef EMI_HEAPTRACE
extern "C" void dc_heaptrace_mark(uint32_t logPos);
extern "C" void dc_heaptrace_dump(int num);
extern "C" void dc_heaptrace_dump_serial();
#endif
static volatile int g_logSync = 0; // dc_log_sync : chaque ligne part aussi tout de suite sur le port serie
// 02/12 (sauvegarde dans la salle des coffres : instruction illegale dans __dreamcast_get_ticks, code de KOS ecrase
// pendant l'ecriture de LUAS) : pendant une sauvegarde, empreinte de chaque bloc de 256 octets du code, verifiee a
// chaque ligne du journal ; le premier bloc change est ecrit (adresse, contenu) : il est abime entre la ligne
// precedente et celle-ci.
static uint32_t *g_textSum = nullptr;
static uint32_t g_textBlocks = 0;
static bool g_textBad = false;
static void serialOut(const char *c, int k);
static uint32_t textBlockSum(uint32_t a) {
	const uint32_t *w = (const uint32_t *)(uintptr_t)a;
	uint32_t h = 2166136261u;
	for (int i = 0; i < 64; i++) h = (h ^ w[i]) * 16777619u;
	return h;
}
static void textSnap() {
	const uint32_t lo = 0x8c010000u, hi = ((uint32_t)(uintptr_t)&_etext) & ~255u;
	const uint32_t n = (hi - lo) / 256;
	if (!g_textSum) { g_textSum = (uint32_t *)malloc(n * 4); g_textBlocks = g_textSum ? n : 0; }
	for (uint32_t i = 0; i < g_textBlocks; i++) g_textSum[i] = textBlockSum(lo + i * 256);
	g_textBad = false;
}
extern "C" void irq_save_regs(void); // entry.s de KOS : juste au-dessus de la pile des interruptions (krn_stack, 4 Ko)
static int g_textReports = 0;
static void textCheck() {
	if (!g_textSum || g_textBad) return;
	// pile des interruptions de KOS : dans la section du code, elle change a chaque interruption (journal du 02/12 :
	// fausse alerte sur le bloc 8c22a200)
	const uint32_t stkHi = (uint32_t)(uintptr_t)&irq_save_regs, stkLo = stkHi - 4096 - 256;
	for (uint32_t i = 0; i < g_textBlocks; i++) {
		const uint32_t a = 0x8c010000u + i * 256;
		if (a + 256 > stkLo && a < stkHi + 256) continue;
		const uint32_t h = textBlockSum(a);
		if (h == g_textSum[i]) continue;
		g_textSum[i] = h; // chaque changement n'est ecrit qu'une fois
		if (++g_textReports >= 8) g_textBad = true;
		char m[160];
		int k = snprintf(m, sizeof m, "\n*** CODE ABIME depuis la ligne precedente : bloc %08lx (256 octets) :\n", (unsigned long)a);
		serialOut(m, k);
		const uint8_t *p = (const uint8_t *)(uintptr_t)a;
		for (int r = 0; r < 256; r += 32) {
			k = snprintf(m, sizeof m, "%08lx", (unsigned long)(a + r));
			for (int j = 0; j < 32; j++) k += snprintf(m + k, sizeof m - k, "%s%02x", (j & 3) ? "" : " ", p[r + j]);
			m[k++] = '\n';
			serialOut(m, k);
		}
		return;
	}
}
// 06/12 (journal 027 : 2,5 Mo ecrases par les statistiques periodiques pendant une longue pause ; la video et la
// sauvegarde perdues) : anneau a part de 32 Ko pour les lignes qui ne sont pas des statistiques periodiques (PROF,
// PVR, PMU, SON, IO, RAM tas, LUAZONE, TRANSITION, TEX, TOUCHE), ajoute a la fin de chaque journal ecrit.
enum { kEvtRing = 32 * 1024 };
static char g_evtRing[kEvtRing];
static uint32_t g_evtHead = 0, g_evtTail = 0;
static char g_evtLine[256];
static uint32_t g_evtLen = 0;
static bool g_evtTrunc = false;
static bool evtKeep(const char *l, uint32_t n) {
	static const char *const kSkip[] = {"PROF", "PVR", "PMU", "SON ", "IO ", "RAM tas", "LUAZONE", "TRANSITION", "TEX ",
		"TOUCHE", "HEAP ", "IMAGE LENTE", "  ", nullptr};
	if (n <= 1) return false;
	for (int i = 0; kSkip[i]; i++) {
		const size_t k = strlen(kSkip[i]);
		if (n >= k && !memcmp(l, kSkip[i], k)) return false;
	}
	return true;
}
static void evtPut(const char *b, size_t n) { // verrou du journal deja pris (ou impossible a prendre)
	for (size_t i = 0; i < n; i++) {
		const char c = b[i];
		if (g_evtLen < sizeof g_evtLine - 1) g_evtLine[g_evtLen++] = c;
		else g_evtTrunc = true;
		if (c != '\n') continue;
		if (g_evtTrunc) g_evtLine[g_evtLen - 1] = '\n';
		if (evtKeep(g_evtLine, g_evtLen))
			for (uint32_t k = 0; k < g_evtLen; k++) {
				if (g_evtHead - g_evtTail >= kEvtRing) g_evtTail++;
				g_evtRing[g_evtHead++ % kEvtRing] = g_evtLine[k];
			}
		g_evtLen = 0;
		g_evtTrunc = false;
	}
}
static void serialOut(const char *c, int k);
// 06/12 (blocage au chargement de la cuisine : console figee, voix en boucle, ni L + R + Y ni chien de garde, aucun
// journal) : build EMI_TRACE=1 (-DDC_TRACE_LOAD) : pendant 20 s apres chaque changement de decor (ligne « DECOR »),
// chaque ligne du journal ecrite par le fil du jeu reecrit aussitot /sd/emi_trace.txt (12 derniers Ko du journal) :
// apres un blocage, ce fichier montre jusqu'ou le chargement est alle. Lectures du disque au journal pendant ce temps
// (stubs.cpp, g_dcTraceOn). Plusieurs secondes de plus a chaque changement de decor : build de diagnostic seulement.
volatile int g_dcTraceOn = 0;
#ifdef DC_TRACE_LOAD
static uint64_t g_traceUntil = 0;
static volatile int g_traceBusy = 0;
static void traceFlush();
#endif
static void logPut(const char *b, size_t n) {
#ifdef EMI_NOLOG
	return; // EMI_NOLOG : rien n'est garde ni envoye
#endif
	if (g_logSync && !kLogLive) {
		serialOut(b, (int)n); // l'anneau garde aussi la ligne (L + R + Y)
		if (memchr(b, '\n', n)) textCheck();
	}
	const bool lk1 = logLock();
	for (size_t i = 0; i < n; i++) {
		if (g_logHead - g_logTail >= kLogRing) {
			if (kLogLive) { g_logDropped += (uint32_t)(n - i); break; } // en direct : on garde l'ordre, on perd la fin
			g_logTail++;                                                  // a la demande : on ecrase le plus ancien
			g_logDropped++;
		}
		g_logRing[g_logHead % kLogRing] = b[i];
		g_logHead++;
	}
	evtPut(b, n);
#ifdef EMI_HEAPTRACE
	dc_heaptrace_mark(g_logHead); // trace du tas calee sur le journal (dc_heap.cpp)
#endif
	if (lk1) mutex_unlock(&g_logMutex);
#ifdef DC_TRACE_LOAD
	if ((n > 15 && !memcmp(b, "WARNING: DECOR ", 15)) || (n > 36 && !memcmp(b, "EMI-DC : changement de decor demande", 36))) {
		g_traceUntil = timer_ms_gettime64() + 20000;
		g_dcTraceOn = 1;
	}
	if (g_dcTraceOn) {
		if (timer_ms_gettime64() > g_traceUntil) g_dcTraceOn = 0;
		else traceFlush();
	}
#endif
}

// signature des fonctions d'ecriture d'un FILE de newlib (taille : int ou size_t selon la version, 32 bits ici)
static int logWrite(struct _reent *, void *, const char *buf, int n) {
	if (n > 0) logPut(buf, (size_t)n);
	return n;
}

// Carte SD sur le port serie (adaptateur SD) : le port sert alors a parler a la carte, plus rien ne doit y partir
// en texte. g_sd vrai = carte montee sur /sd, journal ecrit dans des fichiers.
static bool g_sd = false;
// Pendant la recherche de la carte (dc_sd_init), le port est en mode SPI, emission coupee : un seul octet ecrit
// alors fait attendre scif_write jusqu'a sa limite, et KOS coupe le port serie pour de bon (serial_enabled = 0,
// aucune fonction pour le rallumer). D'ou plus rien sur la console de Flycast, meme avec L+R+Y. Pendant la
// recherche : dbgio coupe (messages de KOS) et fil du journal arrete (il garde l'anneau pour apres).
static volatile bool g_serialHold = false;

#define DC_SCFTDR2 (*(volatile uint8_t *)0xffe8000C)
#define DC_SCFSR2 (*(volatile uint16_t *)0xffe80010)
#ifdef EMI_NOLOG
static void serialOut(const char *, int) {} // EMI_NOLOG : jamais rien sur le port serie
#else
// Ecriture directe dans les registres du port serie (SCIF), sans dbgio : apres la recherche de la carte SD, le
// pilote de KOS peut s'etre coupe pour de bon (serial_enabled = 0 au premier octet en attente trop longue, aucune
// fonction pour le rallumer) ; sous Flycast plus rien ne sortait apres "journal en memoire", meme avec L + R.
// Ici : attente bornee par octet, et apres 3 echecs de suite on abandonne seulement l'envoi en cours.
static void serialRaw(const char *c, int k) {
	static int fails = 0;
	for (int i = 0; i < k; i++) {
		const char ch = c[i];
		for (int rep = (ch == '\n') ? 2 : 1; rep > 0; rep--) {
			const char o = (rep == 2) ? '\r' : ch;   // fin de ligne en \r\n, comme dbgio_write_buffer_xlat
			int t = 200000;
			while (!(DC_SCFSR2 & 0x20) && --t > 0) {}
			if (t <= 0) {
				if (++fails >= 3) return;
				continue;
			}
			fails = 0;
			DC_SCFTDR2 = (uint8_t)o;
			DC_SCFSR2 &= 0xff9f;
		}
	}
}
static void serialOut(const char *c, int k) { if (!g_sd) serialRaw(c, k); }
#endif

// trace du tas (dc_heap.cpp) vers le port serie
extern "C" void dc_serial_write(const char *s, int n) { serialOut(s, n); }

static void logDrainSync() {
	while (g_logTail != g_logHead) {
		char c[64];
		int k = 0;
		while (k < 64 && g_logTail != g_logHead) c[k++] = g_logRing[g_logTail++ % kLogRing];
		serialOut(c, k);
	}
	int t = 200000;
	while (!(DC_SCFSR2 & 0x40) && --t > 0) {} // derniers octets partis (TEND)
}

// Journal sur la carte SD : /sd/emi_log_NNN.txt, premier numero libre (001 a 999). Vrai si ecrit.
static char g_sdLast[96];      // resultat du dernier essai d'ecriture (message a l'ecran)
static char g_sdState[96] = "carte SD : non cherchee"; // resultat de dc_sd_init

// Dictionnaire des chaines du demarrage (photo Lua, lsave.cpp) ecrit une fois sur la carte SD (emi_dict.txt, s'il
// n'y est pas deja) avec le premier journal : sert sur PC a relire les parties de la console (outil des modeles de
// tables des sauvegardes) et a comparer avec le demarrage simule. Une chaine par ligne, \n et \\ echappes.
namespace Grim { uint32_t lua_dcDictCount(); const char *lua_dcDictGet(uint32_t i); uint32_t lua_dcDictSig(); } // lsave.cpp (uint32 = uint32_t, unsigned long sur SH4)
static void sdDumpDict() {
#ifdef EMI_HAVE_SD
	static bool done = false;
	if (done || !g_sd) return;
	const uint32_t n = Grim::lua_dcDictCount();
	if (!n) return;
	done = true;
	FILE *t = fopen("/sd/emi_dict.txt", "r");
	if (t) { fclose(t); return; }
	FILE *f = fopen("/sd/emi_dict.txt", "w");
	if (!f) return;
	fprintf(f, "EMI-DC dictionnaire %08x %u\n", (unsigned)Grim::lua_dcDictSig(), (unsigned)n);
	for (uint32_t i = 0; i < n; i++) {
		const char *c = Grim::lua_dcDictGet(i);
		for (; c && *c; c++) {
			if (*c == '\n') fputs("\\n", f);
			else if (*c == '\\') fputs("\\\\", f);
			else fputc(*c, f);
		}
		fputc('\n', f);
	}
	fclose(f);
	fs_fat_sync("/sd");
	fprintf(stderr, "EMI-DC : dictionnaire du demarrage ecrit dans /sd/emi_dict.txt (%u chaines)\n", (unsigned)n);
#endif
}

static bool sdDump() {
	g_sdLast[0] = 0;
#ifdef EMI_HAVE_SD
	if (!g_sd) return false;
	static int next = 1;
	static char chunk[4096];
	char name[40];
	FILE *f = nullptr;
	for (; next < 1000; next++) {
		snprintf(name, sizeof name, "/sd/emi_log_%03d.txt", next);
		FILE *t = fopen(name, "r");
		if (!t) break;
		fclose(t);
	}
	if (next >= 1000) { snprintf(g_sdLast, sizeof g_sdLast, "carte SD : 999 journaux deja presents"); return false; }
	if (!(f = fopen(name, "w"))) {
		snprintf(g_sdLast, sizeof g_sdLast, "carte SD : creation de %s impossible (errno %d)", name + 4, errno);
		return false;
	}
	next++;
	const bool lk2 = logLock();
	const uint32_t end = g_logHead, dropped = g_logDropped;
	uint32_t pos = g_logTail;
	if (lk2) mutex_unlock(&g_logMutex);
	int k = snprintf(chunk, sizeof chunk, "===== JOURNAL EMI-DC : %u octets (%u plus anciens ecrases) =====\n",
		(unsigned)(end - pos), (unsigned)dropped);
	bool ok = fwrite(chunk, 1, (size_t)k, f) == (size_t)k;
	while (ok && pos != end) {
		size_t n = 0;
		const bool lk3 = logLock();
		if (pos < g_logTail) pos = g_logTail; // ecrase pendant l'ecriture
		while (n < sizeof chunk && pos != end) chunk[n++] = g_logRing[pos++ % kLogRing];
		if (lk3) mutex_unlock(&g_logMutex);
		ok = fwrite(chunk, 1, n, f) == n;
		thd_pass();
	}
	k = snprintf(chunk, sizeof chunk, "===== FIN DU JOURNAL =====\n");
	if (ok) ok = fwrite(chunk, 1, (size_t)k, f) == (size_t)k;
	{ // anneau des evenements (lignes hors statistiques periodiques), plus long dans le temps
		const bool lk4 = logLock();
		uint32_t ep = g_evtTail;
		const uint32_t ee = g_evtHead;
		if (lk4) mutex_unlock(&g_logMutex);
		k = snprintf(chunk, sizeof chunk, "===== EVENEMENTS (hors statistiques periodiques) : %u octets =====\n", (unsigned)(ee - ep));
		if (ok) ok = fwrite(chunk, 1, (size_t)k, f) == (size_t)k;
		while (ok && ep != ee) {
			size_t n = 0;
			const bool lk5 = logLock();
			if (ep < g_evtTail) ep = g_evtTail;
			while (n < sizeof chunk && ep != ee) chunk[n++] = g_evtRing[ep++ % kEvtRing];
			if (lk5) mutex_unlock(&g_logMutex);
			ok = fwrite(chunk, 1, n, f) == n;
		}
		k = snprintf(chunk, sizeof chunk, "===== FIN DES EVENEMENTS =====\n");
		if (ok) ok = fwrite(chunk, 1, (size_t)k, f) == (size_t)k;
	}
	if (fclose(f)) ok = false;
	fs_fat_sync("/sd");
	fprintf(stderr, "EMI-DC : journal %s %s\n", ok ? "ecrit dans" : "ECHEC d'ecriture de", name);
	sdDumpDict();
#ifdef EMI_HEAPTRACE
	dc_heaptrace_dump(next - 1); // /sd/emi_heap_NNN.bin, meme numero que le journal
#endif
	snprintf(g_sdLast, sizeof g_sdLast, ok ? "Journal ecrit : carte SD, %s" : "carte SD : ECHEC d'ecriture de %s", name + 4);
	return ok;
#else
	return false;
#endif
}

// envoie sur le port serie tout ce que l'anneau contient a cet instant (ou l'ecrit sur la carte SD si elle est montee)
// quiet : appel du chien de garde, sans dc_osd (fprintf : le fil bloque peut garder le verrou de stderr)
static void logDump(bool quiet = false) {
	const bool sd = sdDump();
	if (g_sd) { // carte montee : ecrite ou echec, rien sur le port serie (il parle a la carte)
		if (!quiet) dc_osd(6000, "%s", g_sdLast[0] ? g_sdLast : "carte SD : rien ecrit");
		(void)sd;
		return;
	}
	if (!quiet) dc_osd(6000, "%s ; journal sur le port serie", g_sdState);
	char m[96];
	const bool lk4 = logLock();
	const uint32_t end = g_logHead, dropped = g_logDropped;
	uint32_t pos = g_logTail;
	if (lk4) mutex_unlock(&g_logMutex);
	int k = snprintf(m, sizeof m, "\n===== JOURNAL EMI-DC : %u octets (%u plus anciens ecrases) =====\n",
		(unsigned)(end - pos), (unsigned)dropped);
	serialOut(m, k);
	while (pos != end) {
		char c[128];
		int n = 0;
		const bool lk5 = logLock();
		if (pos < g_logTail) pos = g_logTail; // ecrase pendant l'envoi
		while (n < 128 && pos != end) c[n++] = g_logRing[pos++ % kLogRing];
		if (lk5) mutex_unlock(&g_logMutex);
		serialOut(c, n);
		thd_pass();
	}
	k = snprintf(m, sizeof m, "===== FIN DU JOURNAL =====\n");
	serialOut(m, k);
#ifdef EMI_HEAPTRACE
	dc_heaptrace_dump_serial(); // pas de carte SD : la trace du tas suit le journal (lignes HT)
#endif
}

// diagnostic des videos (gfx_pvr.cpp) : vrai = conversion YUV->RGB logicielle au lieu du convertisseur du PVR
extern volatile bool g_emiNoHwYuv;
void dc_heap_report(int top); // dc_heap.cpp

// Raccourcis, lus par le fil du jeu a chaque lecture de la manette (dc_input.cpp) : le fil du journal, de priorite
// plus basse, ne tourne pas tant que le jeu ne s'arrete jamais d'attendre (il ne voyait donc jamais les touches).
//   L + R + Y : diagnostic du jeu (qui parle, chores, taches Lua) puis envoi du journal ; L + R + X : conversion YUV des videos ; L + R + B : repartition du tas
//   L + R + haut (croix) : ombres portees des personnages activees / coupees
//   L + R seuls tenus 3 s : diagnostic du jeu, repartition du tas puis journal (deux touches : pour un clavier qui ne voit pas
//   trois touches a la fois)
void dcTestTone(); // dc_backend.cpp : son d'essai (la continu, sans disque ni decodage)
extern void (*g_dcDiagHook)(); // grim.cpp (patch diagdump) : parleurs, chores en cours, taches Lua
extern bool g_emiShadows; // gfx_pvr.cpp : ombres portees des personnages (L + R + haut)
void dc_hotkeys(const cont_state_t *st) {
	static bool was[6];
	static uint64_t lrSince = 0;
	const bool lr = st && st->ltrig > 200 && st->rtrig > 200;
	const uint32_t keys[4] = {CONT_Y, CONT_X, CONT_B, CONT_A};
	bool on[6];
	for (int k = 0; k < 4; k++) on[k] = lr && (st->buttons & keys[k]);
	on[5] = lr && (st->buttons & CONT_DPAD_UP);
	const uint64_t now = timer_ms_gettime64();
	if (!lr || (st->buttons & (CONT_Y | CONT_X | CONT_B | CONT_A | CONT_DPAD_UP))) lrSince = 0;
	else if (!lrSince) lrSince = now;
	on[4] = lrSince && now - lrSince >= 3000;
	for (int k = 0; k < 6; k++) {
		if (on[k] && !was[k]) {
			if (k == 5) {
				g_emiShadows = !g_emiShadows;
				fprintf(stderr, "OMBRES des personnages : %s\n", g_emiShadows ? "ACTIVEES" : "coupees");
			} else if (k == 0) {
				if (g_dcDiagHook)
					g_dcDiagHook(); // etat du jeu ecrit dans le journal juste avant son envoi
				logDump();
			} else if (k == 1) {
				g_emiNoHwYuv = !g_emiNoHwYuv;
				fprintf(stderr, "VIDEO : conversion YUV %s\n", g_emiNoHwYuv ? "LOGICIELLE" : "materielle (PVR)");
			} else if (k == 2) {
				dc_heap_report(30);
			} else if (k == 3) {
				dcTestTone();
			} else {
				if (g_dcDiagHook)
					g_dcDiagHook();
				dc_heap_report(30);
				logDump();
			}
		}
		was[k] = on[k];
	}
}

static void *logThread(void *) {
	for (;;) {
		if (g_serialHold) {
			thd_sleep(20);
			continue;
		}
		if (!kLogLive) { // les raccourcis sont lus par le fil du jeu (dc_hotkeys, appele par dc_input_poll)
			thd_sleep(100);
			continue;
		}
		if (g_logTail == g_logHead) {
			if (g_logDropped) {
				char m[64];
				const uint32_t lost = g_logDropped;
				g_logDropped = 0;
				const int k = snprintf(m, sizeof m, "(journal : %u octets perdus, anneau plein)\n", (unsigned)lost);
				serialOut(m, k);
			}
			thd_sleep(20);
			continue;
		}
		// par petits morceaux : le port serie attend en boucle que sa file se vide
		char c[128];
		int k = 0;
		const bool lk6 = logLock();
		while (k < 128 && g_logTail != g_logHead) c[k++] = g_logRing[g_logTail++ % kLogRing];
		if (lk6) mutex_unlock(&g_logMutex);
		serialOut(c, k);
		thd_pass();
	}
	return nullptr;
}

// new sans memoire : etat du tas puis journal complet sur le port serie avant l'arret (sinon KOS redemarre sans
// rien laisser que "Out of memory"). Le journal part aussi sur la carte SD (plantage a la sauvegarde apres une longue
// partie au bar, log 016 : rien d'ecrit) ; 48 Ko gardes de cote au demarrage sont rendus d'abord pour que fopen
// et l'ecriture aient de quoi travailler.
static void *g_oomPad = nullptr;
extern "C" int dc_try_evict(void); // dc_heap.cpp (patch meshevict)
extern "C" size_t dc_heap_free_bytes(); // dc_heap.cpp
extern "C" void dcOomEngineRelease(); // gfx_pvr.cpp : costumes et animations en cache rendus
extern "C" size_t dcIoReleasePagesTry(); // stubs.cpp : pages du cache disque rendues
static void dcNewHandler() {
	// patch meshevict : d'abord la geometrie des modeles hors du decor ; si de la RAM a ete rendue, new reessaie
	// (s'il echoue encore, rien de plus a rendre : on revient ici et c'est l'arret ci-dessous)
	if (dc_try_evict()) return;
	// 12/12 (journal 008 : arrivee au village de l'ile aux singes, 14 Ko refuses avec 200 Ko libres, redemarrage) :
	// avant l'arret, pages du cache disque au-dela des 8 premieres (512 Ko au plus, blocs de 32 Ko ; le code des
	// lectures alloue par malloc, pas par new : on ne peut pas etre au milieu d'une lecture ici). Une fois par demande
	// refusee (g_dcNewFailSeq, dc_heap.cpp). Le vidage des costumes et animations en cache, essaye le 12/12, est retire :
	// console figee a la meme arrivee au village (vidage au milieu du chargement des costumes ?).
	{
		extern uint32_t g_dcNewFailSeq, g_dcNewFailSize, g_dcNewFailCaller; // dc_heap.cpp
		static uint32_t lastSeq = 0;
		if (g_dcNewFailSeq != lastSeq) {
			lastSeq = g_dcNewFailSeq;
			const size_t f0 = dc_heap_free_bytes();
			const size_t got = dcIoReleasePagesTry();
			const size_t f1 = dc_heap_free_bytes();
			fprintf(stderr, "RAM EPUISEE : %u octets refuses (appelant %08x) ; pages du cache disque rendues (%u Ko) : %u -> %u Ko libres%s\n",
				(unsigned)g_dcNewFailSize, (unsigned)g_dcNewFailCaller, (unsigned)(got / 1024), (unsigned)(f0 / 1024),
				(unsigned)(f1 / 1024), got ? ", nouvel essai" : "");
			if (got) return;
		}
	}
	std::set_new_handler(nullptr); // pas de boucle si l'envoi lui-meme manque de memoire
	free(g_oomPad);
	g_oomPad = nullptr;
	struct mallinfo mi = mallinfo();
	fprintf(stderr, "\n*** MEMOIRE EPUISEE (new) : tas %u Ko, utilises %u Ko, libres %u Ko\n",
		(unsigned)(mi.arena / 1024), (unsigned)(mi.uordblks / 1024), (unsigned)(mi.fordblks / 1024));
	extern uint32_t g_dcNewFailSize, g_dcNewFailCaller; // dc_heap.cpp
	fprintf(stderr, "HEAP demande refusee : %u octets par %08x\n", (unsigned)g_dcNewFailSize, (unsigned)g_dcNewFailCaller);
	dc_heap_report(30);
	if (g_sd) {
		if (sdDump()) dc_osd(20000, "Memoire epuisee : journal ecrit sur la carte SD");
	} else if (g_logAsync) {
		if (kLogLive) logDrainSync(); else logDump();
	}
	dbgio_flush();
	abort();
}

// error() de ScummVM (partie illisible, fichier absent...) : journal complet sur le port serie tout de suite. Le
// gestionnaire d'erreur du moteur (debogueur) peut ensuite bloquer sans jamais rendre la main, et L+R+Y ne
// repond plus : sans cela le blocage ne laissait aucune trace.
void dc_log_emergency() {
	static bool done = false;
	if (done) return;
	done = true;
	fputs("\n*** ERREUR FATALE : journal envoye\n", stderr);
	if (g_sd) {
		if (sdDump()) dc_osd(20000, "Erreur : journal ecrit sur la carte SD");
	} else if (g_logAsync) {
		if (kLogLive) logDrainSync(); else logDump();
	}
	dbgio_flush();
}

// Relance du jeu (dc_restart.cpp) : journal en direct vide tout de suite sur le port serie (le fil du journal, en
// basse priorite, ne tourne plus), sinon les dernieres lignes avant le saut sont perdues.
// 02/12 (redemarrage en sauvegardant dans la salle des coffres, sans journal : rien ne sort quand le processeur se
// remet a zero) : pendant une sauvegarde (dc_vmu.cpp), chaque ligne part aussi aussitot sur le port serie, avant
// les 2 Ko precedents de l'anneau ; la derniere ligne recue situe le redemarrage.
// 03/12 nuit : carte SD montee -> les 4 derniers Ko du journal sont ecrits (meme fichier, reecrit) au debut de
// chaque sauvegarde : une console figee pendant la sauvegarde laisse au moins ce qui la precede.
// 06/12 (2) : emi_sauvegarde.txt du journal 028 sans la partie "PENDANT LA SAUVEGARDE" (ajout en mode "a" sans
// effet sur la carte ?) : sdSaveTail reecrit le fichier en entier ("w") depuis g_saveHeadPos
static uint32_t g_saveHeadPos = 0;
// 06/12 (3) : un chargement (DcLzmaReadStream, dc_vmu.cpp) ecrivait aussi emi_sauvegarde.txt et effacait la trace de la
// derniere sauvegarde : il a maintenant son fichier, emi_chargement.txt (dc_log_sync_load)
static const char *g_saveFile = "/sd/emi_sauvegarde.txt";
static const char *g_saveWhat = "SAUVEGARDE";
static void sdSaveMark() {
#ifdef EMI_HAVE_SD
	static char chunk[1024];
	FILE *f = fopen(g_saveFile, "w");
	if (!f) return;
	const bool lk = logLock();
	const uint32_t end = g_logHead;
	uint32_t pos = end - g_logTail > 4096 ? end - 4096 : g_logTail;
	g_saveHeadPos = pos; // 06/12 (2) : debut repris par sdSaveTail, qui reecrit tout le fichier
	if (lk) mutex_unlock(&g_logMutex);
	int k = snprintf(chunk, sizeof chunk, "===== DEBUT DE %s : 4 derniers Ko du journal =====\n", g_saveWhat);
	fwrite(chunk, 1, (size_t)k, f);
	while (pos != end) {
		size_t n = 0;
		const bool lk2 = logLock();
		if (pos < g_logTail) pos = g_logTail;
		while (n < sizeof chunk && pos != end) chunk[n++] = g_logRing[pos++ % kLogRing];
		if (lk2) mutex_unlock(&g_logMutex);
		fwrite(chunk, 1, n, f);
	}
	fclose(f);
	fs_fat_sync("/sd");
#endif
}

// 06/12 : fin de sauvegarde -> lignes ecrites pendant la sauvegarde ajoutees a emi_sauvegarde.txt (32 Ko au plus) :
// les diagnostics de la sauvegarde (modeles de tables, tailles) ne sont plus perdus dans le journal tournant
static uint32_t g_saveMarkPos = 0;
static void sdSaveTail() {
#ifdef EMI_HAVE_SD
	static char chunk[1024];
	FILE *f = fopen(g_saveFile, "w");
	if (!f) return;
	const bool lk = logLock();
	const uint32_t end = g_logHead;
	uint32_t pos = g_saveMarkPos;
	if (end - pos > 32768) pos = end - 32768;
	if (pos < g_logTail) pos = g_logTail;
	uint32_t hp = g_saveHeadPos;
	if (hp < g_logTail) hp = g_logTail;
	if (hp > pos) hp = pos;
	if (lk) mutex_unlock(&g_logMutex);
	int k = snprintf(chunk, sizeof chunk, "===== DEBUT DE %s : %u octets du journal avant =====\n", g_saveWhat, (unsigned)(pos - hp));
	fwrite(chunk, 1, (size_t)k, f);
	while (hp != pos) {
		size_t n = 0;
		const bool lk2 = logLock();
		if (hp < g_logTail) hp = g_logTail;
		while (n < sizeof chunk && hp != pos) chunk[n++] = g_logRing[hp++ % kLogRing];
		if (lk2) mutex_unlock(&g_logMutex);
		fwrite(chunk, 1, n, f);
	}
	k = snprintf(chunk, sizeof chunk, "\n===== PENDANT %s : %u octets du journal =====\n", g_saveWhat[0] == 'S' ? "LA SAUVEGARDE" : "LE CHARGEMENT", (unsigned)(end - pos));
	fwrite(chunk, 1, (size_t)k, f);
	while (pos != end) {
		size_t n = 0;
		const bool lk2 = logLock();
		if (pos < g_logTail) pos = g_logTail;
		while (n < sizeof chunk && pos != end) chunk[n++] = g_logRing[pos++ % kLogRing];
		if (lk2) mutex_unlock(&g_logMutex);
		fwrite(chunk, 1, n, f);
	}
	fclose(f);
	fs_fat_sync("/sd");
#endif
}
#ifdef DC_TRACE_LOAD
static void traceFlush() {
#ifdef EMI_HAVE_SD
	if (!g_sd || g_traceBusy || irq_inside_int()) return;
	kthread_t *t = thd_get_current();
	if (!t || strcmp(t->label, "[kernel]") != 0) return; // fil du jeu seulement (les autres attendent la ligne suivante)
	g_traceBusy = 1;
	static char chunk[1024];
	FILE *f = fopen("/sd/emi_trace.txt", "w");
	if (f) {
		const bool lk = logLock();
		const uint32_t end = g_logHead;
		uint32_t pos = end - g_logTail > 12288 ? end - 12288 : g_logTail;
		if (lk) mutex_unlock(&g_logMutex);
		int k = snprintf(chunk, sizeof chunk, "===== TRACE DU CHARGEMENT (%u ms) =====\n", (unsigned)timer_ms_gettime64());
		fwrite(chunk, 1, (size_t)k, f);
		while (pos != end) {
			size_t m = 0;
			const bool lk2 = logLock();
			if (pos < g_logTail) pos = g_logTail;
			while (m < sizeof chunk && pos != end) chunk[m++] = g_logRing[pos++ % kLogRing];
			if (lk2) mutex_unlock(&g_logMutex);
			fwrite(chunk, 1, m, f);
		}
		fclose(f);
		fs_fat_sync("/sd");
	}
	g_traceBusy = 0;
#endif
}
#endif
void dc_log_sync(bool on);
void dc_log_sync_load(bool on) {
	g_saveFile = "/sd/emi_chargement.txt";
	g_saveWhat = "CHARGEMENT";
	dc_log_sync(on);
	g_saveFile = "/sd/emi_sauvegarde.txt";
	g_saveWhat = "SAUVEGARDE";
}
void dc_log_sync(bool on) {
	if (g_sd && on) { sdSaveMark(); g_saveMarkPos = g_logHead; return; }
	if (g_sd && !on) { if (g_saveMarkPos) sdSaveTail(); g_saveMarkPos = 0; return; }
	if (g_sd || kLogLive || !g_logAsync) return;
	if (on && !g_logSync) {
		textSnap();
		const uint32_t end = g_logHead;
		uint32_t pos = end - g_logTail > 2048 ? end - 2048 : g_logTail;
		const char *m = "\n===== SAUVEGARDE : journal en direct (2 Ko precedents puis chaque ligne) =====\n";
		serialOut(m, (int)strlen(m));
		while (pos != end) {
			char c[128];
			int n = 0;
			while (n < 128 && pos != end) c[n++] = g_logRing[pos++ % kLogRing];
			serialOut(c, n);
		}
	}
	g_logSync = on;
}

void dc_log_flush_now() {
	if (!g_sd && g_logAsync && kLogLive) logDrainSync();
}

void dc_log_async_init() {
	std::set_new_handler(dcNewHandler);
	textSnap(); // table des empreintes du code prise au demarrage (tas vide), refaite a chaque sauvegarde
	if (!g_oomPad) g_oomPad = malloc(48 * 1024);
	if (g_logAsync) return;
	const auto errWrite = stderr->_write, outWrite = stdout->_write;
	stderr->_write = reinterpret_cast<decltype(stderr->_write)>(&logWrite);
	stdout->_write = reinterpret_cast<decltype(stdout->_write)>(&logWrite);
	kthread_attr_t a;
	memset(&a, 0, sizeof a);
	a.create_detached = true;
	a.stack_size = 8 * 1024;
	a.prio = PRIO_DEFAULT + 2; // sous le jeu : ne prend que le temps libre
	a.label = "journal";
	if (thd_create_ex(&a, &logThread, nullptr)) {
		g_logAsync = true;
		if (!kLogLive) {
			const char *m = "EMI-DC : journal en memoire ; L + R + Y pour l'envoyer sur le port serie (ou la carte SD)\n";
			serialOut(m, (int)strlen(m));
		}
	} else { // sans fil : ecriture directe comme avant
		stderr->_write = errWrite;
		stdout->_write = outWrite;
	}
}

// Appele par dc_main juste apres dc_log_async_init. Sans carte (Flycast, cable serie) : port serie remis en mode
// texte, rien ne change. Avec carte FAT (partition 1, MBR) : montee sur /sd, sortie serie coupee.
// 11/12 (blocages au changement de decor : console figee, son qui boucle, emi_blocage.txt reste vide : meme le chien
// de garde, le fil le plus prioritaire, ne tourne plus -> processeur ou bus bloque, interruptions coupees). Plus aucun
// code ne peut ecrire quoi que ce soit apres coup : les etapes risquees sont donc marquees a l'ecran AVANT d'etre
// faites, par de petits carres de couleur ecrits dans l'image affichee (VRAM, adresse lue dans FB_R_SOF1). Figee,
// l'image garde le dernier etat : une photo de l'ecran dit ou elle s'est arretee. Actif seulement si le fichier
// /sd/emi_reperes.txt existe (carres visibles en jeu). 8 cases de 12x12 bordees de blanc en haut a gauche (x 64 + 16 * case, y 44) :
//  case 0 image du jeu : rouge attente du PVR, vert dessin, bleu fin d'image (envoi au PVR), jaune scripts / moteur
//  case 1 lecture du disque (cyan)       case 2 memoire son par le fil du jeu (magenta)
//  case 3 memoire son par un autre fil (magenta)   case 4 envoi de texture en VRAM (blanc)
//  case 5 tas (malloc / free) par le fil du jeu (orange)   case 6 tas par un autre fil (orange)
//  case 7 fil son en train de servir les voix (violet)   gris : rien en cours
extern "C" {
volatile int g_dcCrumbOn = 0;
static kthread_t *volatile g_dcCrumbMain = nullptr;
int dc_crumb_main() { return thd_get_current() == g_dcCrumbMain; }
static volatile uint8_t g_crumbState[8];
static void crumbPaint(volatile uint32_t *fb, int slot, int code) {
	static const uint16_t kCol[10] = {0x4208, 0xf800, 0x07e0, 0x001f, 0xffe0, 0x07ff, 0xf81f, 0xffff, 0xfc00, 0x801f};
	const uint32_t c = kCol[(unsigned)code < 10 ? code : 0];
	const uint32_t w = c | (c << 16), white = 0xffffffffu;
	// case de 12x12 pixels : bord blanc de 2 pixels, centre 8x8 de la couleur (mots de 2 pixels RGB565, 320 par ligne)
	const int x0 = (64 + slot * 16) / 2, y0 = 44;
	for (int y = 0; y < 12; y++) {
		volatile uint32_t *row = fb + (y0 + y) * 320 + x0;
		const bool edge = y < 2 || y >= 10;
		for (int x = 0; x < 6; x++)
			row[x] = (edge || x == 0 || x == 5) ? white : w;
	}
}
static volatile uint32_t *crumbFb() {
	const uint32_t sof = *(volatile uint32_t *)0xa05f8050 & 0x007ffffcu; // debut de l'image affichee (FB_R_SOF1)
	return (volatile uint32_t *)(0xa5000000u + sof);
}
void dc_crumb_draw(int slot, int code) {
	if (slot < 0 || slot > 7) return;
	g_crumbState[slot] = (uint8_t)code;
	crumbPaint(crumbFb(), slot, code);
}
// 12/12 : au debut de chaque image (pvr_hal_kos ensureScene), toutes les cases repeintes dans l'image affichee : la
// derniere image affichee porte toujours l'etat complet (avant, une case n'etait peinte qu'a son changement, dans
// l'image affichee a ce moment-la, ensuite redessinee par le PVR)
void dc_crumb_redraw() {
	volatile uint32_t *fb = crumbFb();
	for (int k = 0; k < 8; k++) crumbPaint(fb, k, g_crumbState[k]);
}
}

static void watchStart();
static void hangPrepare();
void dc_sd_init() {
#if defined(EMI_HAVE_SD) && !defined(EMI_NOLOG)
	const uint64_t t0 = timer_ms_gettime64();
	g_serialHold = true;
	thd_sleep(30); // le fil du journal finit son morceau en cours
	dbgio_flush();
	dbgio_disable();
	int rc = -1, tries = 0;
	while (tries < 3 && (rc = sd_init()) != 0) { // carte lente a repondre a la mise sous tension : 3 essais
		tries++;
		sd_shutdown();
		thd_sleep(100);
	}
	if (rc != 0) {
		scif_init(); // port de nouveau en mode texte (journal serie, Flycast)
		dbgio_enable();
		g_serialHold = false;
		snprintf(g_sdState, sizeof g_sdState, "Pas de carte SD (sd_init %d, %d essais)", rc, tries);
		fprintf(stderr, "EMI-DC : pas de carte SD sur le port serie (sd_init %d, %d essais, %u ms) ; journal sur le port serie\n",
			rc, tries, (unsigned)(timer_ms_gettime64() - t0));
		dc_osd(20000, "%s", g_sdState); // message de mise au point (a retirer a la fin) ; 20 s : le jeu met du temps a afficher
		return;
	}
	static kos_blockdev_t dev;
	uint8_t type = 0;
	const char *err = nullptr;
	if (sd_blockdev_for_partition(0, &dev, &type))
		err = "premiere partition illisible (carte en MBR attendue)";
	else if (fs_fat_init())
		err = "fs_fat_init";
	else if (fs_fat_mount("/sd", &dev, FS_FAT_MOUNT_READWRITE))
		err = "partition pas en FAT (exFAT ? reformater en FAT32)";
	if (err) {
		sd_shutdown();
		scif_init();
		dbgio_enable();
		g_serialHold = false;
		fprintf(stderr, "EMI-DC : carte SD presente mais inutilisable : %s (type de partition %02x)\n", err, (unsigned)type);
		snprintf(g_sdState, sizeof g_sdState, "Carte SD inutilisable : %s", err);
		dc_osd(20000, "%s", g_sdState);
		return;
	}
	watchStart();
	g_sd = true; // dbgio reste coupe : plus aucun texte du systeme sur le port, il parle a la carte
	g_serialHold = false; // le fil du journal ne sort plus rien sur le port (serialOut : g_sd)
	fprintf(stderr, "EMI-DC : carte SD montee sur /sd (%u ms) ; L + R + Y ecrit le journal dans /sd/emi_log_NNN.txt\n",
		(unsigned)(timer_ms_gettime64() - t0));
	// essai d'ecriture tout de suite : une carte montee mais en lecture seule ou pleine se voit des le demarrage
	hangPrepare(); // 06/12 : fichier du chien de garde, ecrit sans malloc en cas de blocage
	{ // reperes de blocage a l'ecran (dc_crumb_draw) : seulement si un fichier emi_reperes* est a la racine de la carte
		// 11/12 soir : fs_open("/sd/emi_reperes.txt") ne le trouvait pas sur la carte de l'utilisateur (nom enregistre
		// autrement : majuscules, ".txt.txt" de Windows...). Recherche dans le dossier, sans tenir compte de la casse.
		char found[64] = "";
		file_t d = fs_open("/sd", O_RDONLY | O_DIR);
		if (d != FILEHND_INVALID) {
			const dirent_t *e;
			while ((e = fs_readdir(d)) != nullptr) {
				char low[12];
				int i = 0;
				for (; i < 11 && e->name[i]; i++) low[i] = (char)tolower((unsigned char)e->name[i]);
				low[i] = 0;
				if (!strcmp(low, "emi_reperes")) { strncpy(found, e->name, sizeof found - 1); break; }
			}
			fs_close(d);
		}
		if (found[0]) {
			g_dcCrumbMain = thd_get_current();
			g_dcCrumbOn = 1;
			fprintf(stderr, "EMI-DC : reperes de blocage a l'ecran actifs (fichier %s)\n", found);
			for (int k = 0; k < 8; k++) dc_crumb_draw(k, 0);
		} else {
			fprintf(stderr, "EMI-DC : pas de fichier emi_reperes sur la carte : reperes de blocage a l'ecran coupes\n");
		}
	}
	FILE *t = fopen("/sd/emi_test.txt", "w");
	const bool wr = t && fputs("EMI-DC : essai d'ecriture\n", t) >= 0;
	const int werr = errno;
	if (t) fclose(t);
	fs_fat_sync("/sd");
	if (wr)
		snprintf(g_sdState, sizeof g_sdState, "Carte SD OK (type %02x) : L+R+Y ecrit le journal", (unsigned)type);
	else
		snprintf(g_sdState, sizeof g_sdState, "Carte SD montee mais ECRITURE IMPOSSIBLE (errno %d)", werr);
	dc_osd(20000, "%s", g_sdState); // message de mise au point (a retirer a la fin) ; 20 s : le jeu met du temps a afficher
#elif !defined(EMI_NOLOG)
	fputs("EMI-DC : build sans prise en charge de la carte SD (dc/sd.h ou fat/fs_fat.h absents de KOS)\n", stderr);
#endif
}

// ecrit le journal sur la carte SD si elle est montee (fin des videos de test...) ; vrai si ecrit
bool dc_log_save_sd() { return sdDump(); }

// Etat de chaque fil (etiquette, etat, priorite, PC/PR ou il s'est arrete, ce qu'il attend) : apres un plantage ou
// un blocage, montre qui attend quoi (dc_prof.py resout les adresses).
#if defined(KOS_VERSION_MAJOR) && (KOS_VERSION_MAJOR > 2 || (KOS_VERSION_MAJOR == 2 && KOS_VERSION_MINOR >= 1))
// 02/12 : ecrit directement dans l'anneau du journal (sans fprintf ni verrou de stderr, que le fil bloque peut garder)
static void logLine(const char *fmt, ...) {
	char b[192];
	va_list ap;
	va_start(ap, fmt);
	const int k = vsnprintf(b, sizeof b, fmt, ap);
	va_end(ap);
	if (k > 0) logPut(b, (size_t)(k < (int)sizeof b ? k : (int)sizeof b - 1));
}
static int thdDumpCb(kthread_t *t, void *) {
	// pile : bas, taille, pointeur de pile sauve (hors de [bas, bas + taille] : debordement)
	const uint32_t lo = (uint32_t)(uintptr_t)t->stack, sp = (uint32_t)t->context.r[15];
	logLine("FIL %-16s etat %d prio %d pc %08lx pr %08lx attente %s ; pile %08lx + %u, sp %08lx%s\n", t->label, (int)t->state,
		(int)t->prio, (unsigned long)t->context.pc, (unsigned long)t->context.pr, t->wait_msg ? t->wait_msg : "-",
		(unsigned long)lo, (unsigned)t->stack_size, (unsigned long)sp,
		lo && (sp < lo || sp > lo + t->stack_size) ? " DEBORDEMENT" : "");
	// 13/12 : adresses de code trouvees sur la pile (appelants probables, a resoudre avec le .elf) : pc/pr seuls
	// montraient genwait_wait pour tous les fils en attente
	if (lo && sp >= lo && sp < lo + t->stack_size && t != thd_get_current()) {
		char b[160];
		int k = snprintf(b, sizeof b, "  pile %s :", t->label);
		int found = 0;
		for (uint32_t a = sp & ~3u; a + 4 <= lo + t->stack_size && found < 14 && a < sp + 512; a += 4) {
			const uint32_t v = *(const volatile uint32_t *)(uintptr_t)a;
			if (v >= 0x8c010000u && v < (uint32_t)(uintptr_t)&_etext && !(v & 1)) {
				k += snprintf(b + k, sizeof b - k, " %lx", (unsigned long)(v & 0xffffff));
				found++;
				if (k >= (int)sizeof b - 8) break;
			}
		}
		logLine("%s\n", b);
	}
	return 0;
}
void dc_thread_dump(const char *why) {
	logLine("===== FILS (%s) =====\n", why);
	thd_each(thdDumpCb, nullptr);
}
#else
static void logLine(const char *fmt, ...) {
	char b[192];
	va_list ap;
	va_start(ap, fmt);
	const int k = vsnprintf(b, sizeof b, fmt, ap);
	va_end(ap);
	if (k > 0) logPut(b, (size_t)(k < (int)sizeof b ? k : (int)sizeof b - 1));
}
void dc_thread_dump(const char *why) { logLine("===== FILS (%s) : KOS trop ancien =====\n", why); }
#endif

// Battements : fil son (dc_backend.cpp) et jeu (fin d'image, ou image de la video MPEG) ; un chien de garde ecrit
// le journal sur la carte SD si l'un s'arrete (blocage : sans lui, console figee sans trace).
volatile uint32_t g_dcBeatSnd = 0, g_dcBeatGame = 0;
// 06/12 (blocage en entrant dans la cuisine, sans journal, meme du chien de garde) : piste probable, un fil bloque
// dans malloc / free (tas abime) ou tenant leur verrou ; le chien de garde se bloquait alors lui-meme dans fopen
// (malloc). Fichier /sd/emi_blocage.txt cree et rempli des le montage de la carte (clusters deja alloues) et garde
// ouvert : en cas de blocage, il est reecrit en place par fs_seek / fs_write, sans fopen ni malloc, avant la tentative
// habituelle (emi_log_NNN.txt).
enum { kHangBytes = 136 * 1024 };
static file_t g_hangFd = FILEHND_INVALID;
static void hangPrepare() {
#ifdef EMI_HAVE_SD
	static char sp[1024];
	memset(sp, ' ', sizeof sp);
	sp[sizeof sp - 1] = '\n';
	g_hangFd = fs_open("/sd/emi_blocage.txt", O_WRONLY | O_CREAT | O_TRUNC);
	if (g_hangFd == FILEHND_INVALID) { fprintf(stderr, "EMI-DC : /sd/emi_blocage.txt IMPOSSIBLE A CREER\n"); return; }
	for (int i = 0; i < kHangBytes / (int)sizeof sp; i++)
		if (fs_write(g_hangFd, sp, sizeof sp) != (ssize_t)sizeof sp) {
			fs_close(g_hangFd); g_hangFd = FILEHND_INVALID;
			fprintf(stderr, "EMI-DC : /sd/emi_blocage.txt : ecriture refusee a %d Ko\n", i);
			return;
		}
	fs_fat_sync("/sd");
	fprintf(stderr, "EMI-DC : /sd/emi_blocage.txt pret (136 Ko, reecrit par le chien de garde en cas de blocage)\n");
#endif
}
static void hangWrite() {
#ifdef EMI_HAVE_SD
	if (g_hangFd == FILEHND_INVALID) return;
	static char chunk[2048];
	if (fs_seek(g_hangFd, 0, SEEK_SET) < 0) return;
	const bool lk = logLock();
	const uint32_t end = g_logHead;
	uint32_t pos = end - g_logTail > kHangBytes - 4096 ? end - (kHangBytes - 4096) : g_logTail;
	if (lk) mutex_unlock(&g_logMutex);
	int k = snprintf(chunk, sizeof chunk, "===== BLOCAGE : journal ecrit par le chien de garde (%u ms) =====\n",
		(unsigned)timer_ms_gettime64());
	size_t total = (size_t)k;
	fs_write(g_hangFd, chunk, (size_t)k);
	while (pos != end && total < kHangBytes - 64) {
		size_t m = 0;
		const bool lk2 = logLock();
		if (pos < g_logTail) pos = g_logTail;
		while (m < sizeof chunk && pos != end && total + m < kHangBytes - 64) chunk[m++] = g_logRing[pos++ % kLogRing];
		if (lk2) mutex_unlock(&g_logMutex);
		fs_write(g_hangFd, chunk, m);
		total += m;
	}
	k = snprintf(chunk, sizeof chunk, "\n===== FIN DU BLOCAGE =====\n");
	fs_write(g_hangFd, chunk, (size_t)k);
	total += (size_t)k;
	memset(chunk, ' ', sizeof chunk);
	while (total < kHangBytes) {
		const size_t m = kHangBytes - total < sizeof chunk ? kHangBytes - total : sizeof chunk;
		fs_write(g_hangFd, chunk, m);
		total += m;
	}
	fs_fat_sync("/sd");
#endif
}
static void watchDumpLog() {
	if (g_sd) {
		hangWrite();
		dc_log_save_sd();
		return;
	}
	if (!g_logAsync) return;
	if (kLogLive) logDrainSync(); else logDump(true);
}
static void *watchThread(void *) {
	bool lryWas = true;
	uint32_t ls = g_dcBeatSnd, lg = g_dcBeatGame;
	uint64_t ts = timer_ms_gettime64(), tg = ts;
	bool done = false;
	for (;;) {
		thd_sleep(500);
		const uint64_t now = timer_ms_gettime64();
		if (g_dcBeatSnd != ls) { ls = g_dcBeatSnd; ts = now; }
		if (g_dcBeatGame != lg) { lg = g_dcBeatGame; tg = now; }
		// reparti (les deux battent de nouveau) : un blocage suivant sera signale aussi
		if (done && now - ts < 1000 && now - tg < 1000) {
			done = false;
			logLine("BLOCAGE termine : le son et le jeu repartent\n");
		}
		// 02/12 (plantage a la sauvegarde / au chargement sans rien au journal) : sans carte SD, le blocage n'etait
		// ecrit nulle part (L + R + Y est lu par le fil du jeu, bloque ; en direct, le fil du journal, sous le jeu, ne
		// tourne plus). Le chien de garde envoie maintenant lui-meme le journal sur le port serie, et lit L + R + Y quand
		// le jeu n'a plus fait d'image depuis 2 s.
		bool ask = false;
		// 13/12 (jeu fige apres une victoire au Monkey Kombat, Flycast : musique arretee, L + R + Y sans effet, aucun
		// BLOCAGE ecrit ; le jeu faisait sans doute encore des images, le chien de garde ignorait donc la manette) :
		// L + R + Y tenus 2 s font toujours la liste des fils et l'envoi du journal, meme si le jeu fait des images.
		{
			static uint64_t heldSince = 0;
			static bool heldDone = false;
			maple_device_t *c2 = maple_enum_type(0, MAPLE_FUNC_CONTROLLER);
			const cont_state_t *s2 = c2 ? (const cont_state_t *)maple_dev_status(c2) : nullptr;
			const bool lry2 = s2 && s2->ltrig > 200 && s2->rtrig > 200 && (s2->buttons & CONT_Y);
			if (!lry2) { heldSince = 0; heldDone = false; }
			else if (!heldSince) heldSince = now;
			else if (!heldDone && now - heldSince >= 2000) {
				heldDone = true;
				logLine("*** L+R+Y tenus 2 s (chien de garde) : fil son sans tour depuis %u ms, jeu sans image depuis %u ms\n",
					(unsigned)(now - ts), (unsigned)(now - tg));
				dc_thread_dump("L+R+Y tenus");
				watchDumpLog();
			}
		}
		if (now - tg > 2000) {
			maple_device_t *cont = maple_enum_type(0, MAPLE_FUNC_CONTROLLER);
			const cont_state_t *cs = cont ? (const cont_state_t *)maple_dev_status(cont) : nullptr;
			const bool lry = cs && cs->ltrig > 200 && cs->rtrig > 200 && (cs->buttons & CONT_Y);
			ask = lry && !lryWas;
			lryWas = lry;
		} else {
			lryWas = true; // jeu vivant : L + R + Y est pour dc_hotkeys
		}
		if (ask || (!done && (now - ts > 3000 || now - tg > 30000))) {
			if (!ask) done = true;
			logLine("*** BLOCAGE%s : fil son sans tour depuis %u ms, jeu sans image depuis %u ms\n",
				ask ? " (L+R+Y)" : "", (unsigned)(now - ts), (unsigned)(now - tg));
			dc_thread_dump("BLOCAGE");
			watchDumpLog();
		}
	}
	return nullptr;
}
static void watchStart() {
	kthread_attr_t a = {};
	a.create_detached = true;
	a.stack_size = 16 * 1024;
	a.prio = PRIO_DEFAULT - 3; // au-dessus de tout le jeu
	a.label = "garde";
	thd_create_ex(&a, &watchThread, nullptr);
}

// Plantage (exception) : le fil fautif est detourne vers crashSave (contexte de fil normal, pile a part) qui ecrit
// le journal sur la carte SD ; les autres fils continuent. Avant, la boucle infinie dans le gestionnaire figeait
// tout sans trace quand le port serie sert a la carte SD (son de la video en boucle : la puce son rejoue son anneau).
static uint8_t g_crashStack[32 * 1024] __attribute__((aligned(32)));
static volatile int g_crashCount = 0;
static void logDumpRaw(const char *why);
static volatile uint32_t g_crashInfo[8]; // excHandler : valide, code, PC, PR, SP, TEA, R4, R5
static void excReportVals(uint32_t code, uint32_t pcv, uint32_t prv, uint32_t spv, uint32_t tea, uint32_t r4, uint32_t r5, bool inExc);
static void crashSave() {
	if (g_crashInfo[0])
		excReportVals(g_crashInfo[1], g_crashInfo[2], g_crashInfo[3], g_crashInfo[4], g_crashInfo[5], g_crashInfo[6], g_crashInfo[7], false);
	fprintf(stderr, "*** PLANTAGE : fil '%s' arrete\n", thd_get_current()->label);
	dc_thread_dump("PLANTAGE");
	if (g_sd) {
		hangWrite(); // 12/12 : d'abord le fichier prepare (sans malloc : le tas peut etre plein), puis le journal habituel
		if (dc_log_save_sd()) dc_osd(20000, "Plantage : journal ecrit sur la carte SD");
	} else if (g_logAsync && !kLogLive) {
		logDumpRaw("plantage");
	}
	for (;;) thd_sleep(1000);
}

static void excOut(const char *s) {
#ifdef EMI_NOLOG
	return;
#endif
	// 02/12 : directement sur le port serie (dbgio peut etre coupe apres la recherche de la carte SD), et plus d'ecran
	// en exception : dc_log -> bfont_draw prend un verrou de KOS -> assertion "thd_poll : !irq_inside_int()" ; chaque
	// exception finissait ainsi en "ASSERTION FAILURE" en boucle puis redemarrage, sans le rapport.
	serialOut(s, (int)strlen(s));
	if (!g_logSync) logPut(s, strlen(s));
	if (!irq_inside_int())
		dc_log(s);
}

static void excReportVals(uint32_t code, uint32_t pcv, uint32_t prv, uint32_t spv, uint32_t tea, uint32_t r4, uint32_t r5, bool inExc) {
	g_ready = true; // meme si le PVR est actif : mieux vaut un texte abime que rien
	if (inExc && g_logAsync && !g_logSync && !g_sd) logDrainSync(); // 12/12 : pas avec la carte SD (serialOut n'ecrit rien et les lignes etaient perdues pour le journal SD) ; dernieres lignes du journal d'abord (sans verrou : on est en exception ; deja parties si journal en direct)
	char buf[256];
	snprintf(buf, sizeof buf, "\n*** EXCEPTION SH4 code=%03x\nPC=%08lx PR=%08lx\nSP=%08lx TEA=%08lx\nR4=%08lx R5=%08lx\n",
	         (unsigned)code, (unsigned long)pcv, (unsigned long)prv, (unsigned long)spv, (unsigned long)tea,
	         (unsigned long)r4, (unsigned long)r5);
	excOut(buf);
	if (code == 0x1E0)
		excOut("*** ECRITURE A UNE ADRESSE INTERDITE (0 a 1 Mo ou 5 a 6 Mo : pointeur nul + decalage ?) ; PC = instruction suivant l'ecriture\n");
	// 02/12 : instructions autour de PC telles qu'en memoire (a comparer au programme : code ecrase ou non)
	{
		const uint32_t pc = pcv & ~1u;
		if (pc >= 0x8c010000u && pc < 0x8d000000u - 64) {
			const uint16_t *ins = (const uint16_t *)(uintptr_t)(pc - 16);
			int k = snprintf(buf, sizeof buf, "CODE %08lx :", (unsigned long)(pc - 16));
			for (int i = 0; i < 24 && k < (int)sizeof buf - 8; i++) k += snprintf(buf + k, sizeof buf - k, " %04x", ins[i]);
			snprintf(buf + k, sizeof buf - k, "\n");
			excOut(buf);
		}
	}
	// Pile : mots qui ressemblent a des adresses de retour dans le code (a passer a sh-elf-addr2line).
	const uint32_t lo = 0x8c010000u, hi = (uint32_t)(uintptr_t)&_etext; // _etext : declare par arch/arch.h (fin du code)
	uint32_t sp = spv & ~3u;
	int found = 0;
	if (sp >= 0x8c000000u && sp < 0x8d000000u - 4096) {
		excOut("PILE");
		for (int i = 0; i < 1024 && found < 24; i++) {
			const uint32_t w = ((const uint32_t *)(uintptr_t)sp)[i];
			if (w >= lo && w < hi && !(w & 1)) {
				snprintf(buf, sizeof buf, " %08lx", (unsigned long)w);
				excOut(buf);
				found++;
			}
		}
		excOut("\n");
	}
}

static void excReport(irq_t code, irq_context_t *ctx) {
	excReportVals((uint32_t)code, (uint32_t)ctx->pc, (uint32_t)ctx->pr, (uint32_t)ctx->r[15], *(volatile uint32_t *)0xFF00000C,
		(uint32_t)ctx->r[4], (uint32_t)ctx->r[5], true);
}

static void excHandler(irq_t code, irq_context_t *ctx, void *) {
	static volatile int seen = 0;
	if (seen++ > 4) for (;;) {} // rapports en cascade : les premiers suffisent
	// 13/12 (village de l'ile aux singes : Flycast redemarre sans aucune ligne du rapport, la vraie console se fige) :
	// le rapport (snprintf, journal...) se faisait ici, sur la petite pile des interruptions de KOS ; s'il la deborde,
	// une exception arrive pendant l'exception (SR.BL = 1) et le SH4 se remet a zero. Desormais, rien de lourd ici :
	// l'etat est copie, puis retour d'exception dans crashSave (fil normal, pile de 32 Ko) qui fait le rapport.
	// Sans carte SD aussi (Flycast) : le journal part alors sur le port serie.
	if (g_crashCount++ == 0 && code != 0x1C0 /* NMI */) {
		g_crashInfo[0] = 1; g_crashInfo[1] = (uint32_t)code; g_crashInfo[2] = (uint32_t)ctx->pc; g_crashInfo[3] = (uint32_t)ctx->pr;
		g_crashInfo[4] = (uint32_t)ctx->r[15]; g_crashInfo[5] = *(volatile uint32_t *)0xFF00000C;
		g_crashInfo[6] = (uint32_t)ctx->r[4]; g_crashInfo[7] = (uint32_t)ctx->r[5];
		ctx->pc = (uint32_t)(uintptr_t)&crashSave;
		ctx->pr = 0;
		ctx->r[15] = (uint32_t)(uintptr_t)(g_crashStack + sizeof g_crashStack - 64);
		return;
	}
	excReport(code, ctx);
	for (;;) {} // pas de thd_sleep ici : on est dans le gestionnaire d'exception
}

// Exception dans un gestionnaire d'interruption ("double faute" pour KOS) : sans rien, KOS appelle arch_panic puis
// arch_abort -> retour au chargeur (la console "redemarre"), sans journal (crash au bar apres rechargement, 29/11).
// KOS appelle d'abord le gestionnaire EXC_DOUBLE_FAULT : on y ecrit l'etat, puis, si possible, on quitte
// l'interruption pour finir dans crashSave (fil normal) qui ecrit le journal sur la carte SD. Il faut pour cela remettre
// a 0 le drapeau "dans une interruption" de KOS (variable statique de irq.c), dont l'adresse est lue dans le code de
// irq_inside_int (mov.l @(disp,pc) : litteral = adresse de la variable), verifiee contre sa valeur courante.
// entry.s de KOS (non declare par les en-tetes de KOS 2.3) ; faible : absent -> pas de sortie de l'interruption
extern "C" void irq_force_return(void) __attribute__((weak));
static volatile int *findInsideInt() {
	const uint16_t *f = (const uint16_t *)(uintptr_t)&irq_inside_int;
	for (int i = 0; i < 6; i++) {
		const uint16_t op = f[i];
		if ((op & 0xF000) == 0xD000) { // mov.l @(disp,pc),Rn
			const uint32_t pc = (uint32_t)(uintptr_t)&f[i];
			const uint32_t lit = ((pc + 4) & ~3u) + (uint32_t)(op & 0xFF) * 4;
			const uint32_t addr = *(const uint32_t *)(uintptr_t)lit;
			if (addr >= 0x8c000000u && addr < 0x8d000000u && !(addr & 3)) return (volatile int *)(uintptr_t)addr;
			return nullptr;
		}
	}
	return nullptr;
}

static void dblHandler(irq_t code, irq_context_t *ctx, void *) {
	static volatile int seen = 0;
	if (seen++) for (;;) {} // une exception pendant le rapport : on garde le premier rapport
	if (g_logSync) textCheck();
	char buf[160];
	const uint32_t expevt = *(volatile uint32_t *)0xFF000024, intevt = *(volatile uint32_t *)0xFF000028;
	snprintf(buf, sizeof buf, "\n*** EXCEPTION DANS UNE INTERRUPTION : interruption en cours %08x, EXPEVT %03x, INTEVT %03x\n",
	         (unsigned)irq_inside_int(), (unsigned)expevt, (unsigned)intevt);
	g_ready = true;
	excOut(buf);
	excReport(code, ctx);
	dc_thread_dump("EXCEPTION DANS UNE INTERRUPTION");
	if (!g_sd || g_crashCount++ != 0) return; // KOS : arch_panic
	volatile int *ii = findInsideInt();
	const int cur = irq_inside_int();
	if (!irq_force_return) { excOut("double faute : irq_force_return absent de KOS, pas de journal SD\n"); return; }
	if (!ii || !cur || *ii != cur) { excOut("double faute : drapeau d'interruption de KOS introuvable, pas de journal SD\n"); return; }
	*ii = 0;
	ctx->pc = (uint32_t)(uintptr_t)&crashSave;
	ctx->pr = 0;
	ctx->r[15] = (uint32_t)(uintptr_t)(g_crashStack + sizeof g_crashStack - 64);
	ctx->sr = (ctx->sr & ~(0x10000000u | 0x20000000u | 0xF0u)); // BL, RB, IMASK a 0 : fil normal, interruptions permises
	irq_force_return();
}

// abort() (assert, std::terminate...) : KOS arch_abort -> retour au chargeur sans trace. Journal sur la carte SD d'abord.
// 02/12 (la console redemarre des qu'on appuie sur Start, journal en memoire perdu) : sans carte SD, le journal part
// maintenant sur le port serie avant le redemarrage (envoi brut : sans verrou ni thd_pass, possible en interruption).
static void logDumpRaw(const char *why) {
	char m[96];
	const uint32_t end = g_logHead;
	uint32_t pos = g_logTail;
	if (end - pos > kLogRing) pos = end - kLogRing;
	int k = snprintf(m, sizeof m, "\n===== JOURNAL EMI-DC (%s) : %u octets =====\n", why, (unsigned)(end - pos));
	serialOut(m, k);
	while (pos != end) {
		char c[128];
		int n = 0;
		while (n < 128 && pos != end) c[n++] = g_logRing[pos++ % kLogRing];
		serialOut(c, n);
	}
	k = snprintf(m, sizeof m, "===== FIN DU JOURNAL =====\n");
	serialOut(m, k);
	int t = 200000;
	while (!(DC_SCFSR2 & 0x40) && --t > 0) {} // derniers octets partis (TEND)
}
extern "C" void abort(void) {
	static volatile int once = 0;
	const uint32_t caller = (uint32_t)(uintptr_t)__builtin_return_address(0);
	logLine("*** abort() appele par %08x (fil '%s')\n", (unsigned)caller,
		irq_inside_int() ? "interruption" : thd_get_current()->label);
	if (once++ == 0) {
		if (!irq_inside_int()) dc_thread_dump("ABORT");
		if (g_sd) {
			if (!irq_inside_int() && dc_log_save_sd()) {
				dc_osd(20000, "abort : journal ecrit sur la carte SD");
				thd_sleep(3000);
			}
		} else if (g_logAsync) {
			if (kLogLive) logDrainSync(); else logDumpRaw("abort");
		}
	}
	arch_abort();
	for (;;) {}
}

// Assertion de KOS (02/12, sauvegarde dans la salle des coffres : "*** ASSERTION FAILURE ***" repete ~100 fois puis
// redemarrage, sans jamais le fichier, la ligne ni l'expression : le gestionnaire de KOS se relancait lui-meme). Le
// notre ecrit tout directement sur le port serie (sans dbglog ni verrou), avec les adresses de retour de la pile et
// l'etat des fils, une seule fois.
static void dcAssert(const char *file, int line, const char *expr, const char *msg, const char *func) {
	static volatile int depth = 0;
	if (depth++ == 0) {
		char b[320];
		int k = snprintf(b, sizeof b, "\n*** ASSERTION DE KOS : %s:%d (%s) : %s%s%s ; fil '%s'\n", file ? file : "?", line,
			func ? func : "?", expr ? expr : "?", msg ? " : " : "", msg ? msg : "",
			irq_inside_int() ? "interruption" : thd_get_current()->label);
		if (k > (int)sizeof b - 1) k = sizeof b - 1;
		serialOut(b, k);
		if (!g_logSync) logPut(b, (size_t)k);
		const uint32_t lo = 0x8c010000u, hi = (uint32_t)(uintptr_t)&_etext;
		const uint32_t *sp = (const uint32_t *)__builtin_frame_address(0);
		k = snprintf(b, sizeof b, "PILE");
		int found = 0;
		for (int i = 0; i < 1024 && found < 24 && k < (int)sizeof b - 12; i++) {
			const uint32_t w = sp[i];
			if (w >= lo && w < hi && !(w & 1)) { k += snprintf(b + k, sizeof b - k, " %08lx", (unsigned long)w); found++; }
		}
		b[k++] = '\n';
		serialOut(b, k);
		if (!g_logSync) logPut(b, (size_t)k);
		if (!irq_inside_int()) dc_thread_dump("ASSERTION");
		if (!g_logSync && !g_sd && g_logAsync) logDumpRaw("assertion");
		if (g_sd && !irq_inside_int() && dc_log_save_sd()) thd_sleep(3000);
	}
	// 02/12 : plus d'arch_abort (ubc_shutdown y faisait une exception sous Flycast, d'ou une boucle assertion ->
	// exception -> rapport qui effacait le premier). La console reste figee, le rapport visible.
	for (;;) {}
}

extern "C" void dc_console_suspend() { g_ready = false; }

void dc_console_init() {
	vid_set_mode(DM_640x480, PM_RGB565);
	g_ready = true;
	static const unsigned codes[] = {0x040, 0x060, 0x080, 0x0A0, 0x0E0, 0x100, 0x120, 0x140, 0x160, 0x180, 0x1A0, 0x1C0, 0x1E0, 0x800, 0x820};
	for (unsigned c : codes)
		irq_set_handler((irq_t)c, excHandler, NULL);
	irq_set_handler(EXC_DOUBLE_FAULT, dblHandler, NULL);
	assert_set_handler(dcAssert);
	// 12/12 (blocages complets sans aucune trace en changeant de decor, souvent quand la RAM manque : village de l'ile aux
	// singes) : hypothese d'un pointeur nul (malloc refuse) ecrit avec un decalage, qui tombe en P0 sur la ROM ou sur les
	// registres du systeme (0x005fxxxx = registres de Holly vus sans le cache) et fige le bus. Le controleur de points
	// d'arret du SH4 (UBC) surveille deux zones ou aucun code n'ecrit jamais : 0x00000000-0x000fffff (canal A) et
	// 0x00500000-0x005fffff (canal B), ecritures seulement, toutes tailles. Une ecriture -> exception 0x1E0 -> rapport
	// (excHandler) et journal sur la carte SD (crashSave). L'ecriture a deja eu lieu quand l'exception arrive.
	*(volatile uint32_t *)0xFF200000 = 0x00000000u; // BARA
	*(volatile uint8_t *)0xFF200004 = 0x0D;         // BAMRA : sans ASID, 20 bits bas masques
	*(volatile uint16_t *)0xFF200008 = 0x28;        // BBRA : acces aux donnees, ecriture, toute taille
	*(volatile uint32_t *)0xFF20000C = 0x00500000u; // BARB
	*(volatile uint8_t *)0xFF200010 = 0x0D;         // BAMRB
	*(volatile uint16_t *)0xFF200014 = 0x28;        // BBRB
	*(volatile uint16_t *)0xFF200020 = 0;           // BRCR : exception habituelle, pas de comparaison de donnees
	dc_log("EMI DC : console\n");
}
