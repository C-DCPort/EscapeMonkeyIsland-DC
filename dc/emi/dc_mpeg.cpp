// Cinematiques en MPEG-1 (pl_mpeg) a la place du Bink, avec mesures dans le journal.
// Si Movies/<video>.mpg existe (tools/emi_mpeg.sh), BinkPlayer::loadFile (patch mpegproto) appelle dcMpegPlay :
// la video est jouee ici, en bloquant, avec son son (<video>.dca, decode par la puce son) et les sous-titres du
// Bink, puis le Bink est saute (sur le disque, <video>.m4b est reduit a ses en-tetes : dc/emi/build.sh).
// Comparaison : <video>_2.mpg, <video>_3.mpg... sont joues a la suite s'ils existent, sans saut d'images B, suivis
// d'un ecran de mesures et du journal sur la carte SD. START (ou A) passe la video en cours.
//
// Un fil decode en avance dans un anneau d'images en RAM ; le fil principal convertit aussitot ces images en textures
// YUV422 (convertisseur YUV du PVR, fin attendue : PVR_YUV_STAT) dans un second anneau en VRAM, et affiche la plus
// ancienne a son heure (une scene avec un seul quadrilatere plein ecran). Avance totale = images en RAM + en VRAM.
// En comparaison, un ecran resume ensuite les mesures (lisible sur une vraie console) jusqu'a START/A ou 20 s.
#include "dc_plm.h"
#include "dc_console.h"
#include "dc_prof.h"
#include <stdio.h>
#include <malloc.h>
#include <stdarg.h>
#include <dc/biosfont.h>
#include <dc/pvr/pvr_dma.h>
#include "dc_mpeg_ref.h"

void dcAudioPause(bool pause); // dc_backend.cpp : son du jeu en pause (essais)
// dc_backend.cpp : son des videos (.dca, ADPCM AICA decode par le fil son, joue par un flux KOS sur la puce son)
// hw : ADPCM decode par la puce son (sinon par le processeur, PCM 16 bits)
int dcVideoAudioStartFile(const char *path, int volume, bool hw); // duree en ms, -1 : pas de son
void dcVideoAudioStop();
int dcVideoAudioMs(); // position du son en ms depuis son debut, -1 tant qu'il n'est pas parti
// gfx_pvr.cpp : sous-titres (en-tete SMUSH du .m4b, textes rendus par la police du jeu comme pour le Bink)
struct DcSubEntry { int start, end; char id[48]; };      // images du Bink (debut, fin incluse), cle du texte
struct DcSubQuad { uint32_t hdr[8] __attribute__((aligned(32))); float x, y, w, h, u1, v1; };
int dcSubLoad(const char *name, DcSubEntry *out, int max, double *fps); // -1 : pas de .m4b
void *dcSubCreate(const char *textId);
int dcSubQuads(void *sub, DcSubQuad *out, int max);
void dcSubDestroy(void *sub);
bool dcSubAlive(void *sub);
void dcSubDiag(void *sub, char *buf, int n);
bool dcSubWanted(); // le jeu demande les sous-titres pour cette video (patch mpegsub)

extern bool (*g_dcMpegHook)(const char *name); // engines/grim/movie/bink.cpp (patch mpegproto)
// patch mpegasync : 0 = pas de MPEG (Bink), 1 = jouee en bloquant (comparaison), 2 = lancee en fond (le jeu continue)
extern int (*g_dcMpegStartHook)(const char *name);
void dcPvrHold(bool on);
extern "C" void dcTextCacheFlush(); // gfx_pvr.cpp : textures de texte gardees en cache rendues a la VRAM
void dcPvrMakeRoom(size_t bytes); // pvr_hal_kos.cpp : libere la VRAM du decor si besoin       // pvr_hal_kos.cpp : PVR tenu par le fil de la video, le moteur ne soumet plus rien
void dcGameAudioHold(bool h);  // dc_backend.cpp : sons en cours du jeu en pause, les nouveaux jouent
void dcGameAudioTick();
extern volatile uint32_t g_dcBeatGame; // dc_console.cpp : chien de garde
size_t emiHeapFreeBytes(); // stubs.cpp : RAM libre pour malloc
extern "C" size_t dcIoReleasePages(); // stubs.cpp : pages du cache disque rendues
void dcVideoRamRelease();             // gfx_pvr.cpp : caches du moteur rendus, ramasse-miettes Lua
size_t dcMusicSuspend(bool on);       // dc_mp3.cpp : musique du jeu muette, anneau de lecture rendu (128 Ko)
extern mutex_t g_dcPvrBusMtx; // pvr_hal_kos.cpp : ecritures VRAM du jeu / conversion YUV        // dc_backend.cpp : silence sans mixage tant qu'aucun son du jeu ne joue

namespace {

const char *kRoots[] = {"/cd/EMI/Movies/", "/cd/EMI/movies/", "/cd/Movies/", "/cd/EMI/", nullptr};

bool fileExists(const char *p) {
	file_t f = fs_open(p, O_RDONLY);
	if (f == FILEHND_INVALID) return false;
	fs_close(f);
	return true;
}

bool buttonsDown() {
	maple_device_t *dev = maple_enum_type(0, MAPLE_FUNC_CONTROLLER);
	cont_state_t *st = dev ? (cont_state_t *)maple_dev_status(dev) : nullptr;
	return st && (st->buttons & (CONT_START | CONT_A));
}
// nouvel appui seulement : le bouton A qui a lance la partie peut etre encore enfonce au debut de la video
bool g_armed = false;
bool cancelPressed() {
	const bool down = buttonsDown();
	if (!down) g_armed = true;
	return down && g_armed;
}

struct Stats {
	unsigned n = 0, overBudget = 0, late = 0, runMax = 0, run = 0, starved = 0, minFill = 99, dma = 0, dmaChunks = 0, yuvTimeouts = 0;
	uint64_t decSum = 0, decMax = 0, yuvMax = 0, lateMax = 0;
	unsigned hist[8] = {}; // decodage : <10, <20, <30, <40, <50, <66, <100, >=100 ms
};

void histAdd(Stats &s, uint64_t us) {
	const unsigned ms = (unsigned)(us / 1000);
	const unsigned lim[7] = {10, 20, 30, 40, 50, 66, 100};
	unsigned k = 0;
	while (k < 7 && ms >= lim[k]) k++;
	s.hist[k]++;
}

// Ecran de fin des videos (prototype) : les mesures restent lisibles sur une vraie console, sans journal.
const int kScreenLines = 19;
char g_screen[kScreenLines][54];
int g_screenN = 0;
void screenLine(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void screenLine(const char *fmt, ...) {
	if (g_screenN >= kScreenLines) return;
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(g_screen[g_screenN++], sizeof g_screen[0], fmt, ap);
	va_end(ap);
}

// texte blanc sur fond noir (police du BIOS 12x24), affiche jusqu'a START/A ou 20 s
void showScreen() {
	if (!g_screenN) return;
	const int W = 640, H = 512; // texture "stride" 640 de large, 512 de haut (puissance de 2 pour le PVR)
	uint16_t *buf = (uint16_t *)memalign(32, (size_t)W * H * 2);
	pvr_ptr_t tex = pvr_mem_malloc((size_t)W * H * 2);
	if (!buf || !tex) {
		if (buf) free(buf);
		if (tex) pvr_mem_free(tex);
		return;
	}
	memset(buf, 0, (size_t)W * H * 2);
	for (int i = 0; i < g_screenN; i++)
		bfont_draw_str_ex(buf + (size_t)(16 + i * BFONT_HEIGHT) * W + 16, W, 0xffff, 0x0000, 16, true, g_screen[i]);
	pvr_wait_render_done();
	pvr_txr_load(buf, tex, (size_t)W * H * 2);
	free(buf);
	pvr_poly_cxt_t cxt;
	pvr_poly_cxt_txr(&cxt, PVR_LIST_TR_POLY, PVR_TXRFMT_RGB565 | PVR_TXRFMT_NONTWIDDLED | PVR_TXRFMT_X32_STRIDE, 1024, H,
		tex, PVR_FILTER_NONE);
	cxt.gen.alpha = PVR_ALPHA_DISABLE;
	cxt.blend.src = PVR_BLEND_ONE;
	cxt.blend.dst = PVR_BLEND_ZERO;
	cxt.txr.env = PVR_TXRENV_REPLACE;
	pvr_poly_hdr_t hdr;
	pvr_poly_compile(&hdr, &cxt);
	const float u1 = 640.0f / 1024.0f, v1 = 480.0f / H;
	pvr_vertex_t vtx[4];
	const float xs[4] = {0, 640, 0, 640}, ys[4] = {0, 0, 480, 480}, us[4] = {0, u1, 0, u1}, vs[4] = {0, 0, v1, v1};
	for (int i = 0; i < 4; i++) {
		vtx[i].flags = i == 3 ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX;
		vtx[i].x = xs[i]; vtx[i].y = ys[i]; vtx[i].z = 1.0f;
		vtx[i].u = us[i]; vtx[i].v = vs[i];
		vtx[i].argb = 0xffffffff; vtx[i].oargb = 0;
	}
	g_armed = false;
	const uint64_t t0 = timer_us_gettime64();
	while (!cancelPressed() && timer_us_gettime64() - t0 < 20000000) {
		pvr_wait_ready();
		pvr_txr_set_stride(W);
		pvr_scene_begin();
		pvr_list_begin(PVR_LIST_TR_POLY);
		pvr_prim(&hdr, sizeof hdr);
		for (int i = 0; i < 4; i++) pvr_prim(&vtx[i], sizeof vtx[i]);
		pvr_list_finish();
		pvr_scene_finish();
	}
	pvr_wait_render_done();
	pvr_mem_free(tex);
	while (buttonsDown()) thd_sleep(10);
	g_screenN = 0;
}

// Images d'avance : un fil de decodage (priorite plus basse) remplit un anneau d'images en RAM pendant les passages
// calmes ; le fil principal affiche chaque image a son heure (envoi au convertisseur YUV + scene). Les pics de
// decodage (fondus) puisent dans l'avance au lieu de retarder l'affichage.
const int kRingMax = 8;
const int kVramMax = 5; // textures 640x480 YUV422 de 600 Ko (une reservee a la scene en cours)
enum SlotState { kFree, kTarget, kFull };
// 04/12 nuit (journal 005 : 512x384 et 448x336 refusees au tribunal, 3,4 Mo libres mais pas de bloc de 225 Ko) :
// chaque image d'avance en rangees de macroblocs, par morceaux de ~48 Ko (plm_rows_alloc, moins si la RAM est
// morcelee) ; envoi au convertisseur par morceaux contigus.
const int kRowsMax = 32;
struct Slot {
	uint32_t *mb; // = rows[0] : identifie l'image rendue par pl_mpeg
	uint32_t *rows[kRowsMax]; // macroblocs de chaque rangee dans l'ordre du convertisseur (384 octets chacun)
	uint32_t mask;            // morceaux alloues (plm_rows_free)
	double time;
	uint32_t hash; // empreinte au moment ou l'image est prete (diagnostic)
	volatile int state;
};
struct Ring {
	plm_t *plm;
	Slot slot[kRingMax];
	int count;
	size_t frameBytes;
	double skipLead; // images B sautees sous cette avance (images)
	int mbH;
	size_t rowBytes;
	semaphore_t freeSem, fullSem;
	volatile unsigned produced, consumed;
	volatile int queue[kRingMax]; // emplacements pleins, dans l'ordre d'affichage
	volatile bool eof, stop;
	unsigned copies, skipped;
	bool checkRef;                          // fichier identique a celui des empreintes de reference
	unsigned hashBad, hashChanged;          // images fausses a la sortie du decodeur ; modifiees avant conversion
	int hashFirstBad;
	unsigned refBad, refBadB;  // tranches de 4 Ko des references modifiees entre deux decodages / pendant une image B
	int refWhich;              // 0 : reference avant, 1 : arriere
	unsigned refOff, refFrame; // premiere tranche modifiee, numero de decodage
	volatile uint64_t t0; // origine de l'horloge d'affichage (0 : pas encore commence)
	volatile bool audioOn; // son de la video lance : il devient l'horloge d'affichage des qu'il joue
	double vt0;            // heure (video) de la premiere image affichee = debut du son
	double fps, lastTime;
	bool allowSkip;
	bool zeroCopy; // sinon : pl_mpeg garde ses 3 tampons display (comme a l'origine) et chaque image est copiee
	Stats *s;
	uint64_t budget;
};
// Images B sautees (sans decodage) quand l'avance du decodeur sur l'affichage tombe sous ce nombre d'images
const double kSkipLeadFrames = 4.0;
// Taille d'une texture de video en VRAM. 640 (non puissance de 2, multiple de 32) : texture "stride" de w x h.
// Sinon texture puissance de 2 tw x th dont seules les h premieres rangees sont lues (v <= h / th) : 05/12 (journal
// 002, tribunal : 2 textures 512x512 de 512 Ko seulement, 380 images B sautees sur 1140) : allouee sur h + 1 rangees
// (la rangee h pour le filtrage bilineaire du bord), 385 Ko en 512x384 au lieu de 512.
static uint32_t vidTexBytes(int w, int h, int *twOut = nullptr, int *thOut = nullptr, bool *strideOut = nullptr) {
	int tw = 16, th = 16;
	while (tw < w) tw <<= 1;
	while (th < h) th <<= 1;
	const bool stride = w < tw && (w & 31) == 0;
	if (twOut) *twOut = tw;
	if (thOut) *thOut = th;
	if (strideOut) *strideOut = stride;
	return stride ? (uint32_t)w * h * 2 : (uint32_t)tw * (uint32_t)(h + 1 < th ? h + 1 : th) * 2;
}

uint32_t sparseHash(const uint32_t *p, size_t words) {
	uint32_t h = 2166136261u;
	for (size_t i = 0; i < words; i += 8) { h ^= p[i]; h *= 16777619u; }
	return h;
}
// Meme empreinte que sparseHash sur l'image d'un bloc (une rangee = mbW x 96 mots, multiple de 8)
uint32_t rowsHash(uint32_t *const *rows, int n, size_t rowBytes) {
	uint32_t h = 2166136261u;
	const size_t words = rowBytes / 4;
	for (int r = 0; r < n; r++)
		for (size_t i = 0; i < words; i += 8) { h ^= rows[r][i]; h *= 16777619u; }
	return h;
}
bool slotAlloc(Slot &sl, int mbH, size_t rowBytes) {
	int group = (int)(PLM_ROWS_CHUNK / rowBytes);
	if (group < 1) group = 1;
	if (!plm_rows_alloc(sl.rows, &sl.mask, mbH, rowBytes, group)) return false;
	sl.mb = sl.rows[0];
	return true;
}
void slotFree(Slot &sl, int mbH) {
	plm_rows_free(sl.rows, sl.mask, mbH);
	sl.mask = 0;
	sl.mb = nullptr;
}

volatile int g_mpegBusy;

// Temps processeur de chaque fil pendant une video (KOS >= 2.1 : cpu_time par fil) : qui prend le temps du decodage.
#if defined(KOS_VERSION_MAJOR) && (KOS_VERSION_MAJOR > 2 || (KOS_VERSION_MAJOR == 2 && KOS_VERSION_MINOR >= 1))
#define DC_THD_CPU 1
struct ThdCpu { int n = 0; tid_t tid[24]; char label[24][24]; uint64_t ms[24]; };
int thdCpuCb(kthread_t *t, void *u) {
	ThdCpu *c = (ThdCpu *)u;
	if (c->n >= 24) return 0;
	c->tid[c->n] = t->tid;
	snprintf(c->label[c->n], sizeof c->label[0], "%s", t->label);
	c->ms[c->n] = thd_get_cpu_time(t);
	c->n++;
	return 0;
}
void thdCpuSnap(ThdCpu &c) { c.n = 0; thd_each(thdCpuCb, &c); }
void thdCpuReport(const ThdCpu &a, uint64_t elapsedMs) {
	ThdCpu b;
	thdCpuSnap(b);
	char line[256];
	int o = snprintf(line, sizeof line, "MPEG processeur par fil (%u ms) :", (unsigned)elapsedMs);
	for (int i = 0; i < b.n; i++) {
		uint64_t before = 0;
		for (int j = 0; j < a.n; j++) if (a.tid[j] == b.tid[i]) before = a.ms[j];
		const uint64_t d = b.ms[i] - before;
		if (!elapsedMs || d * 1000 < elapsedMs * 5) continue; // < 0,5 %
		o += snprintf(line + o, sizeof line - o, " %s %.1f%%", b.label[i], 100.0 * (double)d / (double)elapsedMs);
		if (o >= (int)sizeof line - 30) break;
	}
	fprintf(stderr, "%s\n", line);
}
#endif

// Horloge d'affichage, en secondes de video : le son quand il joue (la puce son joue a son rythme ; l'horloge
// systeme derive par rapport a elle, ~2 ms/s mesure sur les videos Bink), l'horloge systeme sinon.
double videoClock(const Ring &r, uint64_t now) {
	if (r.audioOn) {
		const int a = dcVideoAudioMs();
		if (a >= 0) return r.vt0 + a / 1000.0;
	}
	return (double)(now - r.t0) / 1000000.0;
}

int takeFree(Ring &r) {
	for (int i = 0; i < r.count; i++)
		if (r.slot[i].state == kFree) return i;
	return -1;
}

// Sans copie : avant chaque decodage, un emplacement libre devient la cible du decodeur (dcPlmSetTarget) ; l'image
// rendue par plm_decode_video est la precedente, deja dans son emplacement (retrouve par son adresse). Seules les
// toutes premieres images passent par le tampon interne de pl_mpeg et sont copiees.
// Une image : false a la fin du fichier ou a l'arret
bool decodeStep(Ring &r) {
	Stats &s = *r.s;
	{
		if (r.zeroCopy) {
			sem_wait(&r.freeSem);
			if (r.stop) return false;
			const int j = takeFree(r);
			if (j < 0) return false; // ne doit pas arriver (compte du semaphore)
			r.slot[j].state = kTarget;
			dcPlmSetTarget(r.plm, r.slot[j].rows);
		}
		bool skip = false;
		if (r.allowSkip && r.t0) {
			const double clock = videoClock(r, timer_us_gettime64());
			skip = (r.lastTime + 1.0 / r.fps) - clock < r.skipLead / r.fps;
		}
		r.skipped = dcPlmSetSkipB(r.plm, skip);
		const uint64_t a = timer_us_gettime64();
		g_mpegBusy = 1; // profileur : echantillons du fil pendant le decodage (lignes PROFBG)
		plm_frame_t *fr = plm_decode_video(r.plm);
		g_mpegBusy = 0;
		const uint64_t dec = timer_us_gettime64() - a; // inclut les interruptions par l'affichage (quelques ms)
		if (!fr) {
			r.eof = true;
			sem_signal(&r.fullSem);
			return false;
		}
		s.n++;
		s.decSum += dec;
		if (dec > s.decMax) s.decMax = dec;
		histAdd(s, dec);
		if (dec > r.budget) { s.overBudget++; if (++s.run > s.runMax) s.runMax = s.run; } else s.run = 0;
		int k = -1;
		for (int i = 0; i < r.count && r.zeroCopy; i++)
			if (r.slot[i].mb == fr->display && r.slot[i].state == kTarget) { k = i; break; }
		if (k < 0) { // tampon interne : copie dans un autre emplacement libre
			sem_wait(&r.freeSem);
			if (r.stop) return false;
			k = takeFree(r);
			if (k < 0) return false;
			for (int row = 0; row < r.mbH; row++)
				memcpy(r.slot[k].rows[row], fr->rows ? fr->rows[row] : fr->display + row * (r.rowBytes / 4), r.rowBytes);
			r.copies++;
		}
		r.slot[k].time = fr->time;
		r.slot[k].hash = rowsHash(r.slot[k].rows, r.mbH, r.rowBytes);
		if (r.checkRef) {
			const int idx = (int)(fr->time * r.fps + 0.5);
			if (idx >= 0 && idx < kRefCount && kRefHash[idx] != r.slot[k].hash) {
				if (!r.hashBad) r.hashFirstBad = idx;
				r.hashBad++;
			}
		}
		r.lastTime = fr->time;
		r.slot[k].state = kFull;
		r.queue[r.produced % r.count] = k;
		r.produced = r.produced + 1;
		sem_signal(&r.fullSem);
	}
	return true;
}

void *decodeThread(void *p) {
	Ring &r = *(Ring *)p;
	while (decodeStep(r)) {}
	return nullptr;
}

// Une video : renvoie false si elle n'a pas pu etre ouverte ; cancelled si START/A ; allowSkip : images B sautees
// en cas de retard ; skippedOut : nombre d'images B sautees
struct Mode {
	const char *label;
	bool skip;      // images B sautees en cas de retard
	bool zeroCopy;  // decodage directement dans l'anneau
	bool dma;  // conversion YUV par DMA (sinon store queues)
	int vmax;  // textures en VRAM (1 : une seule, convertie juste avant l'affichage de son image)
	bool bounce; // lectures disque par un tampon intermediaire (diagnostic)
	bool mute;   // son du jeu en pause pendant la video (musique : plus de lectures disque ni de mixage)
	bool sync;   // decodage dans le fil principal, sans fil a part (comme mpegtest)
	bool noconv; // images comptees et jetees : ni conversion YUV ni affichage (aucun DMA vers le PVR)
};
// Sous-titres d'une video : heures en secondes = image du Bink / cadence du Bink (la video MPEG est tiree du Bink
// a la meme duree). Un texte est cree (police du jeu, textures) ~1 s avant son debut, hors du moment ou il apparait.
struct SubTrack {
	const DcSubEntry *e = nullptr;
	int n = 0;
	double fps = 0;
	int idx = 0;                   // premier sous-titre pas encore fini
	void *cur = nullptr; int curIdx = -1;
	void *next = nullptr; int nextIdx = -1;
	DcSubQuad q[4];
	int nq = 0;
	unsigned shownCount = 0;
	uint64_t createUs = 0, createMax = 0; // temps de preparation des textes (police, textures)
	// Video en fond : le jeu charge la suite pendant la video et peut remplir la VRAM ; une reserve (rendue juste
	// avant chaque creation, reprise apres) garde la place des textures des sous-titres (journal 021 : textes sans
	// image une fois sur trois aux docks).
	pvr_ptr_t reserve = nullptr;
	uint32_t reserveBytes = 0;
	unsigned retries = 0;
	int redo = 0;                  // essais restants pour le sous-titre en cours sans image
	void takeReserve() {
		if (reserveBytes && !reserve && pvr_mem_available() > reserveBytes + 64 * 1024) {
			reserve = pvr_mem_malloc(reserveBytes);
			// 05/12 (journal 006, tribunal : "pvr_mem: ERROR" a chaque sous-titre, VRAM libre mais morcelee) : reserve
			// moitie moins grande au prochain essai, abandonnee sous 32 Ko (plus d'echec repete a chaque texte)
			if (!reserve) reserveBytes = reserveBytes / 2 >= 32 * 1024 ? reserveBytes / 2 : 0;
		}
	}
	void freeReserve() { if (reserve) { pvr_mem_free(reserve); reserve = nullptr; } }
	void *make(int i) {
		const uint64_t a = timer_us_gettime64();
		freeReserve();
		void *t = dcSubCreate(e[i].id);
		takeReserve();
		const uint64_t d = timer_us_gettime64() - a;
		createUs += d;
		if (d > createMax) createMax = d;
		return t;
	}
	double t0(int i) const { return e[i].start / fps; }
	double t1(int i) const { return (e[i].end + 1) / fps; }
	// Video en fond : textes crees et detruits par le fil du moteur ; un texte retire n'est detruit (texture rendue)
	// qu'apres 3 scenes du fil de la video (le PVR a fini de le lire).
	volatile unsigned *scenes = nullptr;
	struct Dead { void *p; unsigned at; } dead[8];
	int nDead = 0;
	void drop(void *&p, int &i) {
		if (p) {
			if (scenes && nDead < 8) dead[nDead++] = {p, *scenes};
			else dcSubDestroy(p);
		}
		p = nullptr; i = -1;
	}
	void reap(bool all) {
		int k = 0;
		for (int j = 0; j < nDead; j++) {
			if (all || *scenes - dead[j].at >= 3) dcSubDestroy(dead[j].p);
			else dead[k++] = dead[j];
		}
		nDead = k;
	}
	void clear() { drop(cur, curIdx); drop(next, nextIdx); nq = 0; freeReserve(); }
	// avant d'afficher l'image d'heure t (secondes de video)
	void update(double t) {
		if (!n || fps <= 0) return;
		while (idx < n && t >= t1(idx)) idx++;
		if (cur && (t >= t1(curIdx) || t < t0(curIdx))) { drop(cur, curIdx); nq = 0; }
		if (next && nextIdx < idx) drop(next, nextIdx); // image sautee par-dessus
		if (!cur && idx < n && t >= t0(idx)) {
			redo = 0;
			if (nextIdx == idx) { cur = next; curIdx = nextIdx; next = nullptr; nextIdx = -1; }
			else { cur = make(idx); curIdx = idx; }
			nq = cur ? dcSubQuads(cur, q, 4) : 0;
			if (!nq) { // texte detruit par le jeu ou texture refusee (VRAM) : refait une fois
				char d[256];
				dcSubDiag(cur, d, sizeof d);
				fprintf(stderr, "MPEG sous-titre %d sans image (%s, VRAM libre %u Ko, reserve %s) : %s ; refait\n", idx,
					dcSubAlive(cur) ? "texture absente" : "texte detruit par le jeu", (unsigned)(pvr_mem_available() / 1024),
					reserve ? "oui" : "non", d);
				drop(cur, curIdx);
				cur = make(idx); curIdx = idx;
				nq = cur ? dcSubQuads(cur, q, 4) : 0;
				retries++;
				if (!nq) {
					dcSubDiag(cur, d, sizeof d);
					fprintf(stderr, "MPEG sous-titre %d refait sans image : %s ; nouvel essai aux images suivantes\n", idx, d);
					redo = 8;
				}
			}
			shownCount++;
			fprintf(stderr, "MPEG sous-titre %d (%.2f-%.2f s) %s : %d ligne(s) a l'image de %.2f s\n", idx, t0(idx), t1(idx),
				e[idx].id, nq, t);
		}
		else if (cur && !nq && redo > 0 && curIdx == idx && t < t1(idx)) { // encore sans image : nouvel essai
			redo--;
			drop(cur, curIdx);
			cur = make(idx); curIdx = idx;
			nq = cur ? dcSubQuads(cur, q, 4) : 0;
			retries++;
			if (nq || !redo) {
				char d[256];
				dcSubDiag(cur, d, sizeof d);
				fprintf(stderr, "MPEG sous-titre %d %s a l'image de %.2f s : %s\n", idx, nq ? "enfin affiche" : "abandonne", t, d);
			}
		}
		const int want = (cur && curIdx == idx) ? idx + 1 : idx;
		if (!next && want < n && want != curIdx && t0(want) - t < 1.0) {
			next = make(want);
			nextIdx = next ? want : -1;
		}
	}
	void draw() const { drawQuads(q, nq); }
	static void drawQuads(const DcSubQuad *q, int nq) {
		for (int i = 0; i < nq; i++) {
			const DcSubQuad &l = q[i];
			pvr_prim((void *)l.hdr, 32);
			const float xs[4] = {l.x, l.x + l.w, l.x, l.x + l.w}, ys[4] = {l.y, l.y, l.y + l.h, l.y + l.h};
			const float us[4] = {0.f, l.u1, 0.f, l.u1}, vs[4] = {0.f, 0.f, l.v1, l.v1};
			for (int k = 0; k < 4; k++) {
				pvr_vertex_t v __attribute__((aligned(32)));
				v.flags = k == 3 ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX;
				v.x = xs[k]; v.y = ys[k]; v.z = 2.0f;
				v.u = us[k]; v.v = vs[k];
				v.argb = 0xffffffff; v.oargb = 0;
				pvr_prim(&v, sizeof v);
			}
		}
	}
};

// Video jouee en fond (le jeu continue : scripts, sons, chargements) : ce fil tient le PVR (dcPvrHold) ; le moteur
// cree et detruit les sous-titres (dcMpegTick) et rend la VRAM a la fin.
struct Async {
	kthread_t *thd = nullptr;
	semaphore_t ready;              // ressources prises : le moteur peut reprendre
	bool readyDone = false, failed = false;
	volatile int state = 0;         // 0 rien, 1 en cours, 2 fil fini (ressources a rendre par le moteur)
	volatile bool stopReq = false;
	volatile double shownT = -1;    // heure video de l'image affichee
	volatile int clockMs = 0;       // heure de la video pour les scripts (system.movieTime)
	volatile unsigned scenes = 0;   // scenes soumises par le fil de la video
	mutex_t subMtx;
	DcSubQuad q[4];                 // sous-titres a dessiner, publies par le moteur
	int nq = 0;
	SubTrack subs;
	pvr_ptr_t vtex[8];
	int vN = 0;
	char path[128], dca[128];
	bool hasDca = false, audioHeld = false;
	int enginePrio = PRIO_DEFAULT;
	uint64_t t0 = 0;
};
Async g_as;

bool playOne(const char *path, const char *dcaPath, bool audioHw, SubTrack &subs, bool &cancelled, bool allowSkip, unsigned &skippedOut, const Mode &mode, Async *as = nullptr) {
	// video reduite (<nom>_p.mpg, 320x240, jouee en cours de partie) : anneaux de pl_mpeg de 64 Ko, 5 images d'avance
	// au plus (le jeu continue pendant la video et a besoin de sa RAM)
	// video moyenne (<nom>_m.mpg, 448x336) : memes anneaux de 64 Ko, 4 images d'avance au plus
	const bool small = strstr(path, "_p.mpg") != nullptr;
	const bool medium = strstr(path, "_m.mpg") != nullptr;
	const bool large = strstr(path, "_g.mpg") != nullptr; // grande 512x384 : 3 images d'avance (le minimum)
	g_dcPlmBufCap = (small || medium || large) ? 64 * 1024 : 128 * 1024;
	g_dcPlmVidCap = small ? 64 * 1024 : 128 * 1024; // images de la 512x384 jusqu'a 53 Ko + reste non lu (journal 023)
	plm_t *plm = plm_create_with_filename(path);
	if (!plm) {
		fprintf(stderr, "MPEG : %s illisible\n", path);
		return false;
	}
	plm_set_audio_enabled(plm, 0);
	plm_set_loop(plm, 0);
	const int w = plm_get_width(plm), h = plm_get_height(plm);
	const double fps = plm_get_framerate(plm);
	if (w <= 0 || h <= 0 || (w & 15) || (h & 15) || fps <= 0) {
		fprintf(stderr, "MPEG : %s : %dx%d %.2f i/s non gere\n", path, w, h, fps);
		plm_destroy(plm);
		return false;
	}
	int tw = 16, th = 16;
	bool stride = false;
	// largeur non puissance de 2 multiple de 32 (640) : texture "stride" de w pixels, comme les videos Bink
	const uint32_t bytes = vidTexBytes(w, h, &tw, &th, &stride);
	// textures de sortie : une par image d'avance en VRAM (jusqu'a kVramMax, en gardant 512 Ko de VRAM libres)
	dcTextCacheFlush();
	pvr_ptr_t vtex[kVramMax];
	int vN = 0;
	while (vN < kVramMax && vN < mode.vmax && (vN == 0 || pvr_mem_available() > bytes + 512 * 1024)) {
		vtex[vN] = pvr_mem_malloc(bytes);
		if (!vtex[vN]) break;
		vN++;
	}
	if (!vN) {
		fprintf(stderr, "MPEG : %s : pas de VRAM pour la texture (%u Ko)\n", path, (unsigned)(bytes / 1024));
		plm_destroy(plm);
		return false;
	}
	const int mbW = w >> 4, mbH = h >> 4, mbTex = (stride ? w : tw) >> 4;
	auto freeVram = [&]() {
		for (int i = 0; i < vN; i++) pvr_mem_free(vtex[i]);
	};

	// anneau d'images en RAM : autant que la RAM le permet (jusqu'a kRingMax), en gardant 512 Ko de marge
	// mode avec copie : 3 tampons display propres a pl_mpeg (fonctionnement d'origine)
	uint32_t *own[3] = {nullptr, nullptr, nullptr};
	if (!mode.zeroCopy) {
		for (int i = 0; i < 3; i++) own[i] = (uint32_t *)dcVidAlloc((size_t)mbW * mbH * 384);
		if (!own[0] || !own[1] || !own[2]) {
			for (int i = 0; i < 3; i++) if (own[i]) dcVidFree(own[i]);
			fprintf(stderr, "MPEG : %s : pas de RAM pour le mode avec copie\n", path);
			freeVram();
			plm_destroy(plm);
			return false;
		}
		dcPlmSetOwnDisplays(plm, own[0], own[1], own[2]);
	}
	auto freeOwn = [&]() {
		for (int i = 0; i < 3; i++) if (own[i]) dcVidFree(own[i]);
	};
	static Ring r;
	memset((void *)&r, 0, sizeof r);
	r.plm = plm;
	r.frameBytes = (size_t)mbW * mbH * 384;
	r.mbH = mbH;
	r.rowBytes = (size_t)mbW * 384;
	const int ringMax = mbH > kRowsMax ? 0 : small ? 5 : medium ? 4 : large ? 3 : kRingMax;
	for (r.count = 0; r.count < ringMax; r.count++)
		if (!slotAlloc(r.slot[r.count], mbH, r.rowBytes)) break;
	const int slotsGot = r.count;           // journal 004 (05/12) : essai reussi puis "pas de RAM pour une image"
	const size_t freeAfterSlots = emiHeapFreeBytes();
	// marge laissee au jeu : RAM libre au total, plus un bloc d'un seul tenant (journaux 008/009 : malloc de 256 ou
	// 512 Ko refuse dans un tas morcele -> taille refusee, et la reserve de secours du tas rendue pour rien)
	if (r.count > 1 && emiHeapFreeBytes() < (small ? 192 * 1024 : (medium || large) ? 256 * 1024 : 512 * 1024))
		slotFree(r.slot[--r.count], mbH);
	if (r.count < (mode.zeroCopy ? 3 : 2)) { // sans copie : une cible tenue par le decodeur + une image prete au moins
		for (int i = 0; i < r.count; i++) slotFree(r.slot[i], mbH);
		fprintf(stderr, "MPEG : %s : pas de RAM pour une image (%u Ko) : %d images obtenues sur %d, %u Ko libres ensuite%s\n",
			path, (unsigned)(r.frameBytes / 1024), slotsGot, ringMax, (unsigned)(freeAfterSlots / 1024),
			slotsGot > r.count ? " (marge du jeu)" : "");
		freeOwn();
		freeVram();
		plm_destroy(plm);
		return false;
	}

	pvr_poly_hdr_t vhdr[kVramMax];
	double vtime[kVramMax];
	for (int i = 0; i < vN; i++) {
		pvr_poly_cxt_t cxt;
		pvr_poly_cxt_txr(&cxt, PVR_LIST_TR_POLY,
			PVR_TXRFMT_YUV422 | PVR_TXRFMT_NONTWIDDLED | (stride ? PVR_TXRFMT_X32_STRIDE : 0), tw, th, vtex[i],
			PVR_FILTER_BILINEAR);
		cxt.gen.alpha = PVR_ALPHA_DISABLE;
		cxt.blend.src = PVR_BLEND_ONE;
		cxt.blend.dst = PVR_BLEND_ZERO;
		cxt.txr.env = PVR_TXRENV_REPLACE;
		pvr_poly_compile(&vhdr[i], &cxt);
	}
	const float u1 = (float)w / tw, v1 = (float)h / th;
	const float sw = (float)vid_mode->width, sh = (float)vid_mode->height; // image etiree plein ecran (4:3)
	pvr_vertex_t vtx[4];
	const float xs[4] = {0, sw, 0, sw}, ys[4] = {0, 0, sh, sh}, us[4] = {0, u1, 0, u1}, vs[4] = {0, 0, v1, v1};
	for (int i = 0; i < 4; i++) {
		vtx[i].flags = i == 3 ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX;
		vtx[i].x = xs[i]; vtx[i].y = ys[i]; vtx[i].z = 1.0f;
		vtx[i].u = us[i]; vtx[i].v = vs[i];
		vtx[i].argb = 0xffffffff; vtx[i].oargb = 0;
	}
	pvr_set_bg_color(0, 0, 0);
	if (g_dcVidArenaBlocks)
		fprintf(stderr, "MPEG : %u Ko en %u blocs pris dans la reserve de la sauvegarde (rendus a la fin de la video)\n",
			(unsigned)(g_dcVidArenaBytes / 1024), (unsigned)g_dcVidArenaBlocks);
	unsigned pieces = 0;
	for (int i = 0; i < r.count; i++) pieces += __builtin_popcount(r.slot[i].mask);
	fprintf(stderr, "MPEG : %s : %dx%d, %.2f i/s, texture %s %u Ko ; avance %d images en RAM (%u Ko, %u morceaux) + %d en VRAM\n",
		path, w, h, fps, stride ? "stride" : "puissance de 2", (unsigned)(bytes / 1024), r.count,
		(unsigned)(r.count * r.frameBytes / 1024), pieces, vN);

	Stats s;
	const uint64_t budget = (uint64_t)(1000000.0 / fps);
	g_dcPlmReadUs = g_dcPlmReadMaxUs = g_dcPlmReadBytes = 0;
	g_dcPlmReads = 0;
	g_dcPlmReadWaits = 0;
	g_dcPlmRaUs = g_dcPlmRaMaxUs = 0;
	g_dcPlmYields = 0;
	r.s = &s;
	r.budget = budget;
	r.fps = fps;
	{
		file_t f = fs_open(path, O_RDONLY);
		r.checkRef = f != FILEHND_INVALID && fs_total(f) == kRefFileSize;
		if (f != FILEHND_INVALID) fs_close(f);
		r.hashFirstBad = -1;
		g_dcPlmVerify = r.checkRef;
		g_dcPlmBounce = mode.bounce;
		g_dcPlmVfyBlocks = g_dcPlmVfyBad = g_dcPlmVfyFirst = g_dcPlmOverruns = 0;
	}
	r.allowSkip = allowSkip && mode.skip;
	r.zeroCopy = mode.zeroCopy;
	// 05/12 (journal 002 : 3 + 2 images d'avance, l'avance ne depasse guere 4 images -> une image B sur deux sautee) :
	// seuil de saut a la moitie des images d'avance, 4 au plus
	r.skipLead = (r.count + vN) * 0.5 < kSkipLeadFrames ? (r.count + vN) * 0.5 : kSkipLeadFrames;
	sem_init(&r.freeSem, r.count);
	sem_init(&r.fullSem, 0);
	kthread_attr_t attr = {};
	attr.stack_size = 32 * 1024;
	attr.prio = PRIO_DEFAULT + 2; // l'affichage (fil principal) passe devant le decodage a l'heure de chaque image
	attr.label = "mpeg";
	kthread_t *thd = mode.sync ? nullptr : thd_create_ex(&attr, decodeThread, &r);
	if (thd) dc_prof_bg(thd, &g_mpegBusy);
	if (!thd && !mode.sync) {
		fprintf(stderr, "MPEG : %s : fil de decodage impossible\n", path);
		sem_destroy(&r.freeSem);
		sem_destroy(&r.fullSem);
		for (int i = 0; i < r.count; i++) slotFree(r.slot[i], mbH);
		freeOwn();
		freeVram();
		plm_destroy(plm);
		return false;
	}
	// remplissage initial de l'anneau en RAM (au plus 3 s) ; la VRAM se remplit au debut de la boucle
	const uint64_t p0 = timer_us_gettime64();
	// son du jeu en pause pendant une video qui a son propre son (journal 012 : la musique de l'ecran titre tournait
	// sous intro_a, et son mixage prenait ~6 % du processeur au decodage) ; repris a la fin
	const bool pauseGame = !as && (mode.mute || dcaPath); // en fond : dcGameAudioHold par le moteur
	if (as) { as->readyDone = true; sem_signal(&as->ready); } // VRAM et RAM prises : le moteur peut reprendre
	if (pauseGame) dcAudioPause(true);
	// synchrone : une image a la fois, seulement s'il reste deux emplacements libres (decodeStep ne doit pas attendre)
	auto syncRoom = [&]() { return !r.eof && sem_count(&r.freeSem) >= 2; };
	if (mode.sync)
		while (syncRoom() && r.produced + 2 < (unsigned)r.count && decodeStep(r)) {}
	else
		while (!r.eof && r.produced < (unsigned)r.count && timer_us_gettime64() - p0 < 3000000 && !(as && as->stopReq)) thd_sleep(5);
	const unsigned prefillMs = (unsigned)((timer_us_gettime64() - p0) / 1000);

	// Boucle du fil principal : des qu'une image est prete en RAM et qu'une texture est libre, elle passe par le
	// convertisseur YUV (l'emplacement RAM est rendu au decodeur) ; a l'heure de la plus ancienne texture, une scene
	// l'affiche. Une texture affichee redevient libre une fois le rendu termine (l'image reste dans le framebuffer).
	uint64_t t0 = 0;
#ifdef DC_THD_CPU
	static ThdCpu cpu0;
	thdCpuSnap(cpu0);
	const uint64_t cpuT0 = timer_ms_gettime64();
#endif
	int audioMs = -1; // duree du son de la video (-1 : sans son)
	unsigned shown = 0;
	int vHead = 0, vFill = 0;
	bool starving = false;
	bool useDma = mode.dma; // passe aux store queues si le DMA echoue
	// la texture de la derniere scene envoyee reste reservee jusqu'a la suivante (son rendu peut ne pas avoir commence)
	const int vCap = vN > 1 ? vN - 1 : 1;
	static uint32_t zero[8] __attribute__((aligned(32)));
	while (true) {
		if (as ? as->stopReq : cancelPressed()) {
			cancelled = true;
			break;
		}
		if (mode.noconv) { // images jetees des qu'elles sont pretes (empreintes deja prises par le decodeur)
			if (r.produced != r.consumed) {
				r.slot[r.queue[r.consumed % r.count]].state = kFree;
				r.consumed = r.consumed + 1;
				sem_signal(&r.freeSem);
				shown++;
				continue;
			}
			if (r.eof) break;
			if (mode.sync) { if (syncRoom()) decodeStep(r); }
			else thd_sleep(2);
			continue;
		}
		if (mode.sync && syncRoom() && r.produced - r.consumed < 2) {
			decodeStep(r);
			continue;
		}
		if (vFill < vCap && r.produced != r.consumed) {
			const int si = r.queue[r.consumed % r.count];
			Slot &sl = r.slot[si];
			if (rowsHash(sl.rows, mbH, r.rowBytes) != sl.hash) r.hashChanged++;
			const int vi = (vHead + vFill) % vN;
			// Le TA doit avoir fini d'avaler la scene precedente (meme entree que le convertisseur : sinon macroblocs
			// melanges aux polygones, image pixellisee sur la vraie console), et son rendu doit etre fini (la texture
			// visee peut etre celle qu'il lit).
			pvr_wait_ready();
			pvr_wait_render_done();
			// Chrono de la conversion pris APRES ces attentes : avant, une attente de rendu longue (console chargee)
			// mangeait les 30 ms de garde, la fin de conversion n'etait plus attendue et la suivante reconfigurait le
			// convertisseur en pleine conversion -> macroblocs ecrits de travers, image en blocs sur la console
			// (jamais sous Flycast, ou la conversion est instantanee).
			if (as) mutex_lock(&g_dcPvrBusMtx); // le jeu n'ecrit pas de texture pendant la conversion
			const uint64_t y0 = timer_us_gettime64();
			if (stride) pvr_txr_set_stride(w);
			PVR_SET(PVR_YUV_ADDR, ((uint32_t)(uintptr_t)vtex[vi]) & 0xffffff);
			PVR_SET(PVR_YUV_CFG, ((uint32_t)(mbH - 1) << 8) | (uint32_t)(mbTex - 1)); // 4:2:0
			(void)PVR_GET(PVR_YUV_CFG);
			// texture stride : macroblocs contigus, envoi par DMA (le processeur reste au decodeur pendant ce temps)
			// par morceaux contigus de rangees (un seul envoi si l'image est d'un bloc) ; un refus au milieu de l'image
			// ne peut venir que du premier envoi (meme adresse de destination, memes tailles)
			bool sent = useDma && mbTex == mbW;
			int sqFrom = 0; // premiere rangee a envoyer par les store queues si le DMA est refuse
			for (int row = 0; sent && row < mbH;) {
				int end = row + 1;
				while (end < mbH && sl.rows[end] == sl.rows[end - 1] + r.rowBytes / 4) end++;
				sent = pvr_dma_yuv_conv(sl.rows[row], (end - row) * r.rowBytes, true, nullptr, nullptr) == 0;
				if (sent) s.dmaChunks++;
				else sqFrom = row;
				row = end;
			}
			if (sent) s.dma++;
			else {
				if (useDma && mbTex == mbW) {
					useDma = false;
					fprintf(stderr, "MPEG : DMA vers le convertisseur YUV refuse, envoi par les store queues\n");
				}
				sq_lock((void *)PVR_TA_YUV_CONV);
				uint32_t *dq = SQ_MASK_DEST((void *)PVR_TA_YUV_CONV);
				for (int my = sqFrom; my < mbH; my++) {
					sq_fast_cpy(dq, sl.rows[my], (size_t)mbW * 12);
					for (int k = 0; k < (mbTex - mbW) * 12; k++) sq_fast_cpy(dq, zero, 1);
				}
				sq_unlock();
			}
			const uint32_t want = (uint32_t)mbH * (uint32_t)mbTex;
			while ((PVR_GET(PVR_YUV_STAT) & 0x1fff) < want && timer_us_gettime64() - y0 < 100000)
				;
			if ((PVR_GET(PVR_YUV_STAT) & 0x1fff) < want) s.yuvTimeouts++;
			if (as) mutex_unlock(&g_dcPvrBusMtx);
			const uint64_t yuv = timer_us_gettime64() - y0;
			if (yuv > s.yuvMax) s.yuvMax = yuv;
			vtime[vi] = sl.time;
			vFill++;
			sl.state = kFree;
			r.consumed = r.consumed + 1;
			sem_signal(&r.freeSem); // l'emplacement RAM est libre des que les macroblocs sont convertis
			continue;
		}
		if (!vFill) {
			if (r.eof && r.produced == r.consumed) break; // fin du fichier
			if (t0 && !starving) s.starved++;
			starving = true;
			thd_sleep(1);
			continue;
		}
		starving = false;
		// heure de l'image : la premiere image fixe l'origine
		uint64_t now = timer_us_gettime64();
		if (!t0) {
			r.t0 = t0 = now - (uint64_t)(vtime[vHead] * 1000000.0);
			// le son part avec la premiere image
			r.vt0 = vtime[vHead];
			if (dcaPath && !mode.mute) {
				audioMs = dcVideoAudioStartFile(dcaPath, 255, audioHw);
				r.audioOn = audioMs >= 0;
			}
		}
		const double clock = videoClock(r, now);
		const double ahead = vtime[vHead] - clock; // s
		if (ahead > 0.001) {
			const unsigned ms = (unsigned)(ahead * 1000.0);
			thd_sleep(ms > 2 ? 2 : (ms ? ms : 1)); // rend la main au decodeur, revient voir s'il y a une image a convertir
			continue;
		}
		if (ahead < -0.010) {
			const uint64_t lateUs = (uint64_t)(-ahead * 1000000.0);
			s.late++;
			if (lateUs > s.lateMax) s.lateMax = lateUs;
		}
		const unsigned fill = (unsigned)vFill + (r.produced - r.consumed);
		if (fill < s.minFill) s.minFill = fill;
		subs.update(vtime[vHead]);
		DcSubQuad aq[4];
		int anq = 0;
		if (as) {
			as->shownT = vtime[vHead];
			as->clockMs = (int)(vtime[vHead] * 1000.0);
			mutex_lock(&as->subMtx);
			anq = as->nq;
			for (int i = 0; i < anq; i++) aq[i] = as->q[i];
			mutex_unlock(&as->subMtx);
		}
		pvr_wait_ready();
		pvr_scene_begin();
		pvr_list_begin(PVR_LIST_TR_POLY);
		pvr_prim(&vhdr[vHead], sizeof vhdr[vHead]);
		for (int i = 0; i < 4; i++) pvr_prim(&vtx[i], sizeof vtx[i]);
		subs.draw();
		if (anq) SubTrack::drawQuads(aq, anq);
		pvr_list_finish();
		pvr_scene_finish();
		if (as) as->scenes = as->scenes + 1;
		g_dcBeatGame = g_dcBeatGame + 1; // chien de garde : la video avance
		vHead = (vHead + 1) % vN;
		vFill--;
		shown++;
		if (shown % 250 == 0)
			fprintf(stderr, "MPEG %u images : decodage moy %u ms max %u ms, %u au-dela de %u ms (suite max %u), "
				"%u en retard (max %u ms), avance min %u, %u fois vide\n",
				shown, s.n ? (unsigned)(s.decSum / s.n / 1000) : 0, (unsigned)(s.decMax / 1000), s.overBudget,
				(unsigned)(budget / 1000), s.runMax, s.late, (unsigned)(s.lateMax / 1000), s.minFill, s.starved);
	}
	// fin normale : laisser finir le son (au plus 1,5 s, START/A coupe)
	int clockGapMs = 0;
	if (r.audioOn) {
		const int a = dcVideoAudioMs();
		if (a >= 0) clockGapMs = (int)((double)(timer_us_gettime64() - t0) / 1000.0 - (r.vt0 * 1000.0 + a));
		const uint64_t e0 = timer_us_gettime64();
		while (!cancelled && dcVideoAudioMs() >= 0 && dcVideoAudioMs() < audioMs && timer_us_gettime64() - e0 < 1500000) {
			if (as ? as->stopReq : cancelPressed()) { cancelled = true; break; }
			thd_sleep(10);
		}
		dcVideoAudioStop();
	}
#ifdef DC_THD_CPU
	thdCpuReport(cpu0, timer_ms_gettime64() - cpuT0);
#endif
	pvr_wait_render_done(); // textures des sous-titres plus lues avant de les liberer
	if (subs.n)
		fprintf(stderr, "MPEG sous-titres montres : %u sur %d ; preparation des textes %u ms en tout, max %u ms\n",
			subs.shownCount, subs.n, (unsigned)(subs.createUs / 1000), (unsigned)(subs.createMax / 1000));
	subs.clear();
	r.stop = true;
	sem_signal(&r.freeSem);
	if (thd) dc_prof_bg(nullptr, nullptr);
	if (thd) thd_join(thd, nullptr);
	if (pauseGame) dcAudioPause(false);
	pvr_wait_render_done();
	const uint64_t total = t0 ? timer_us_gettime64() - t0 : 0;
	skippedOut = r.skipped;
	fprintf(stderr, "MPEG fin %s%s : %u images en %u ms (%.2f i/s prevues), remplissage initial %u ms, avance %d+%d images ; "
		"decodage moy %u ms max %u ms ; au-dela de %u ms : %u (suite max %u) ; en retard : %u (max %u ms) ; avance min %u, "
		"%u fois vide ; YUV max %u us\n",
		path, cancelled ? " (passee)" : "", shown, (unsigned)(total / 1000), fps, prefillMs, r.count, vN,
		s.n ? (unsigned)(s.decSum / s.n / 1000) : 0, (unsigned)(s.decMax / 1000), (unsigned)(budget / 1000), s.overBudget,
		s.runMax, s.late, (unsigned)(s.lateMax / 1000), s.minFill, s.starved, (unsigned)s.yuvMax);
	if (r.audioOn)
		fprintf(stderr, "MPEG son %s : %d ms, image calee sur le son ; horloge systeme - son a la fin : %d ms\n", dcaPath,
			audioMs, clockGapMs);
	else
		fprintf(stderr, "MPEG son : %s\n", dcaPath ? "fichier .dca absent ou invalide, video sans son" : "aucun");
	fprintf(stderr, "MPEG decodage (images) : <10 ms %u, <20 %u, <30 %u, <40 %u, <50 %u, <66 %u, <100 %u, >=100 %u\n",
		s.hist[0], s.hist[1], s.hist[2], s.hist[3], s.hist[4], s.hist[5], s.hist[6], s.hist[7]);
	r.skipped = dcPlmSetSkipB(plm, 0);
	fprintf(stderr, "MPEG sans copie : %u images copiees (debut), %u conversions par DMA (%u envois), %u images B sautees\n",
		r.copies, s.dma, s.dmaChunks, r.skipped);
	fprintf(stderr, "MPEG lecture disque : %u lectures, %u Ko ; decodage arrete %u ms par les lectures (max %u ms, %u attentes du disque) ; "
		"fil lecteur : lecture moy %u ms max %u ms, %u cessions entre tranches\n",
		g_dcPlmReads, (unsigned)(g_dcPlmReadBytes / 1024), (unsigned)(g_dcPlmReadUs / 1000), (unsigned)(g_dcPlmReadMaxUs / 1000),
		g_dcPlmReadWaits, (unsigned)(g_dcPlmReads ? g_dcPlmRaUs / 1000 / g_dcPlmReads : 0), (unsigned)(g_dcPlmRaMaxUs / 1000),
		g_dcPlmYields);
	// resume pour l'ecran de fin (vraie console : pas de journal)
	const char *fn = strrchr(path, '/');
	screenLine("%s%s%s : %u img, avance %d+%d", mode.label, fn ? fn + 1 : path, cancelled ? " (passee)" : "", shown,
		r.count, vN);
	screenLine(" retard %u (max %u ms), vide %u, %u B sautees", s.late, (unsigned)(s.lateMax / 1000), s.starved,
		r.skipped);
	fprintf(stderr, "MPEG ECRAN retard %u (max %u ms) vide %u, %u B sautees\n", s.late, (unsigned)(s.lateMax / 1000),
		s.starved, r.skipped);
	if (r.checkRef)
		screenLine(" empreintes : %u fausses (1re #%d), %u modifiees", r.hashBad, r.hashFirstBad, r.hashChanged);
	else
		screenLine(" empreintes : fichier different de la reference");
	if (r.refBad || r.refBadB) screenLine(" refs modif. : %u entre, %u pendant B", r.refBad, r.refBadB);
	screenLine(" disque : %u blocs lus, %u faux (1er +%u), debord %u", g_dcPlmVfyBlocks, g_dcPlmVfyBad, g_dcPlmVfyFirst,
		g_dcPlmOverruns);
	fprintf(stderr, "MPEG verification disque : %u blocs de 32 Ko verifies, %u faux (premier a +%u), %u debordements\n",
		g_dcPlmVfyBlocks, g_dcPlmVfyBad, g_dcPlmVfyFirst, g_dcPlmOverruns);

	fprintf(stderr, "MPEG references modifiees : %u tranches entre decodages, %u pendant une image B ; premiere : %s +%u "
		"(decodage %u)\n", r.refBad, r.refBadB, r.refWhich ? "arriere" : "avant", r.refOff, r.refFrame);
	screenLine(" decod moy %u max %u ms, conv max %u ms, %u ratees", s.n ? (unsigned)(s.decSum / s.n / 1000) : 0,
		(unsigned)(s.decMax / 1000), (unsigned)(s.yuvMax / 1000), s.yuvTimeouts);
	{
		char vl[54];
		int o = snprintf(vl, sizeof vl, " VRAM");
		for (int i = 0; i < vN && o < (int)sizeof vl - 8; i++)
			o += snprintf(vl + o, sizeof vl - o, " %06x", (unsigned)((uintptr_t)vtex[i] & 0xffffff));
		(void)vl;
		fprintf(stderr, "MPEG textures :%s\n", vl + 5);
	}
	sem_destroy(&r.freeSem);
	sem_destroy(&r.fullSem);
	for (int i = 0; i < r.count; i++) slotFree(r.slot[i], mbH);
	freeOwn();
	if (as) { // VRAM rendue par le moteur (pvr_mem n'est pas protege contre deux fils)
		as->vN = vN;
		for (int i = 0; i < vN; i++) as->vtex[i] = vtex[i];
	} else
		freeVram();
	plm_destroy(plm);
	return true;
}

// name : nom de la video passe par le jeu ("intro_a" ou "intro_a.m4b", eventuellement avec un dossier)
bool startAsync(const char *path, const char *dca, int nSub, const DcSubEntry *subList, double subFps);
// 0 : pas de video MPEG (le Bink joue) ; 1 : jouee ici en bloquant (comparaison) ; 2 : lancee en fond
// 04/12 soir (journal 003 : 3,3 Mo libres, 512x384 refusee au 4e bloc de 295 Ko, 448x336 refusee aussi) : le total
// libre ne dit rien des gros blocs. Essai reel avant de choisir : tampons de pl_mpeg, affichage, 3 plans Y + 6 plans
// Cr/Cb, 3 images d'avance (le minimum) et la marge, dans l'ordre de playOne ; tout est rendu aussitot. Il doit
// rester ensuite kGameKeep octets pour le jeu, qui continue pendant la video. Rend true si tout a ete obtenu.
static const char *g_probeWhy = ""; // etape refusee au dernier essai (journal)
// 06/12 : keep -> si tout a ete obtenu, tout est garde pour pl_mpeg et le lecteur (dcVidKeep : tampons de lecture,
// plans Y / Cr / Cb, morceaux des images) au lieu d'etre rendu, et 96 Ko de plus gardes pour la pile du fil de la
// video (rendus juste avant sa creation). Journal 030 (melt, Lua Bar) : essai de la 512x384 reussi, plans gardes, puis
// "Out of memory for bytes [plm_buffer_create_with_capacity]" : l'essai ne prenait que 2 tampons (pl_mpeg en ouvre 3)
// et les trous rendus etaient repris (pile du fil, sous-titres) avant pl_mpeg.
static void *g_vidSlack = nullptr;
static void dcVidSlackFree() {
	if (g_vidSlack) { free(g_vidSlack); g_vidSlack = nullptr; }
}
static void keepSlot(Slot &sl, int mbH, size_t rowBytes) {
	for (int i = 0; i < mbH && i < 32; i++) {
		if (!(sl.mask & (1u << i))) continue;
		int j = i + 1;
		while (j < mbH && j < 32 && !(sl.mask & (1u << j))) j++;
		dcVidKeep(sl.rows[i], (size_t)(j - i) * rowBytes);
	}
	for (int i = 0; i < mbH && i < 32; i++) sl.rows[i] = nullptr;
	sl.mask = 0;
	sl.mb = nullptr;
}
static bool probeVideoRam(int mbW, int mbH, size_t bufCap, size_t vidCap, size_t margin, size_t *leftOut, bool keep = true) {
	const size_t nmb = (size_t)mbW * mbH;
	const size_t kGameKeep = 800 * 1024;
	const size_t rowBytes = (size_t)mbW * 384;
	void *vid[16];
	int nv = 0;
	void *bufs[3] = {nullptr, nullptr, nullptr};
	bool ok = true;
	const char *why = "";
	// tampons de pl_mpeg : fichier, video, son (plm_buffer_create_with_capacity : capacite + PLM_PEEK_SIZE)
	// (le 2e : anneau des paquets video, vidCap)
	for (int i = 0; i < 3 && ok; i++) ok = (bufs[i] = dcVidAlloc((i == 1 ? vidCap : bufCap) + PLM_PEEK_SIZE)) != nullptr;
	if (!ok) why = "tampons de lecture";
	for (int k = 0; k < 3 && ok; k++) ok = (vid[nv++] = dcVidAlloc(nmb * 256)) != nullptr; // plans Y
	if (!ok && !*why) why = "plans Y";
	for (int k = 0; k < 6 && ok; k++) ok = (vid[nv++] = dcVidAlloc(nmb * 64)) != nullptr;  // plans Cr / Cb
	if (!ok && !*why) why = "plans Cr/Cb";
	// affichage de pl_mpeg et images d'avance : en rangees, par morceaux (comme pl_mpeg et playOne)
	Slot sl[4];
	int ns = 0;
	for (int k = 0; k < 4 && ok; k++) if ((ok = slotAlloc(sl[k], mbH, rowBytes))) ns++;
	if (!ok && !*why) why = "images (morceaux)";
	void *slack = ok ? malloc(96 * 1024) : nullptr; // pile du fil de la video
	if (ok && !slack) { ok = false; why = "pile du fil"; }
	// journaux 008/009 : la marge n'est plus un bloc d'un seul tenant (malloc de 256/512 Ko refuse dans un tas morcele,
	// qui rendait en plus la reserve de secours du tas) : RAM libre au total apres les blocs de la video
	const size_t left = emiHeapFreeBytes();
	if (leftOut) *leftOut = left;
	if (ok && left < kGameKeep + margin) { ok = false; why = "RAM laissee au jeu"; }
	g_probeWhy = why;
	const bool k = ok && keep;
	for (int i = 0; i < ns; i++) {
		if (k) keepSlot(sl[i], mbH, rowBytes);
		else slotFree(sl[i], mbH);
	}
	for (int i = 0; i < nv; i++) {
		if (k) dcVidKeep(vid[i], i < 3 ? nmb * 256 : nmb * 64);
		else dcVidFree(vid[i]);
	}
	for (int i = 0; i < 3; i++) {
		if (!bufs[i]) continue;
		if (k) dcVidKeep(bufs[i], (i == 1 ? vidCap : bufCap) + PLM_PEEK_SIZE);
		else dcVidFree(bufs[i]);
	}
	if (k) { dcVidSlackFree(); g_vidSlack = slack; }
	else free(slack);
	return ok;
}

int mpegStart(const char *name, bool allowAsync) {
	char base[64];
	const char *b = strrchr(name, '/');
	b = b ? b + 1 : name;
	snprintf(base, sizeof base, "%s", b);
	char *dot = strrchr(base, '.');
	if (dot && !strcasecmp(dot, ".m4b")) *dot = 0;
	char path[128];
	const char *root = nullptr;
	// 05/12 : la 640x480 <nom>.mpg peut manquer (hors du disque sauf intro_a / intro_b, build.sh) : une des tailles suffit
	static const char *const kSuffix[] = {"", "_g", "_m", "_p", nullptr};
	for (int i = 0; kRoots[i] && !root; i++)
		for (int k = 0; kSuffix[k]; k++) {
			snprintf(path, sizeof path, "%s%s%s.mpg", kRoots[i], base, kSuffix[k]);
			if (fileExists(path)) { root = kRoots[i]; break; }
		}
	if (!root) return 0;
	snprintf(path, sizeof path, "%s%s.mpg", root, base);
	// 03/12 : video reduite 320x240 <nom>_p.mpg (tools/emi_mpeg.sh petit) quand la RAM libre manque pour la 640x480
	// (~4 Mo : 3 images de reference de 450 Ko + affichage + anneau de 3 images au moins + tampons). Log 018 : video de
	// la banque jamais jouee en cours de partie ("Out of memory ... 0x0 non gere"), comme toutes celles d'apres le debut.
	// 04/12 soir (journal 002, banque : reduite jouee, "qualite pas folle", 3632 Ko libres, processeur 78 % libre) :
	// trois tailles, la plus grande que la RAM permet : pleine 640x480 (~4 Mo), moyenne 448x336 <nom>_m.mpg (~2 Mo :
	// 4 images de 226 Ko + 4 d'avance + tampons), reduite 320x240 <nom>_p.mpg (~1 Mo). Echec -> taille suivante.
	// + grande 512x384 <nom>_g.mpg (~2,5 Mo : 4 images de 295 Ko + 3 d'avance + tampons) des 3,2 Mo libres.
	const int kTiers = 4;
	struct Tier { char path[128]; size_t minFree; const char *label; bool ok; };
	static Tier tiers[kTiers];
	snprintf(tiers[0].path, sizeof tiers[0].path, "%s", path);
	snprintf(tiers[1].path, sizeof tiers[1].path, "%s%s_g.mpg", root, base);
	snprintf(tiers[2].path, sizeof tiers[2].path, "%s%s_m.mpg", root, base);
	snprintf(tiers[3].path, sizeof tiers[3].path, "%s%s_p.mpg", root, base);
	tiers[0].minFree = 4608 * 1024; tiers[0].label = "pleine (640x480)";
	tiers[1].minFree = 3200 * 1024; tiers[1].label = "grande (512x384)";
	tiers[2].minFree = 2816 * 1024; tiers[2].label = "moyenne (448x336)";
	tiers[3].minFree = 0;           tiers[3].label = "reduite (320x240)";
	for (int t = 0; t < kTiers; t++) tiers[t].ok = fileExists(tiers[t].path);
	// 04/12 : avant de choisir, RAM que le moteur sait reprendre seul rendue (costumes et animations en cache,
	// ramasse-miettes Lua, pages du cache disque au-dela de 8) ; tout se reconstitue a la demande apres la video.
	dcVidKeepFlush(); // 06/12 : blocs gardes d'une video precedente (ne devrait pas arriver)
	dcVidSlackFree();
	const size_t ram0 = emiHeapFreeBytes();
	dcVideoRamRelease();
	const size_t ioFreed = dcIoReleasePages();
	// video en fond : la musique du jeu, coupee pendant la video, rend aussi son anneau de lecture (reprise a la fin)
	const size_t musicFreed = allowAsync ? dcMusicSuspend(true) : 0;
	const size_t freeRam = emiHeapFreeBytes();
	fprintf(stderr, "MPEG : RAM rendue par le moteur pour la video : %u -> %u Ko libres (dont cache disque %u Ko, musique %u Ko)\n",
		(unsigned)(ram0 / 1024), (unsigned)(freeRam / 1024), (unsigned)(ioFreed / 1024), (unsigned)(musicFreed / 1024));
	// choix par essai reel des blocs (probeVideoRam) parmi les tailles presentes, de la plus grande a la plus petite ;
	// la plus petite presente est gardee si aucune ne passe (elle tentera sa chance)
	static const int kMbW[kTiers] = {40, 32, 28, 20}, kMbH[kTiers] = {30, 24, 21, 15};
	static const size_t kCap[kTiers] = {128 * 1024, 64 * 1024, 64 * 1024, 64 * 1024};
	static const size_t kVidCap[kTiers] = {128 * 1024, 128 * 1024, 128 * 1024, 64 * 1024}; // g_dcPlmVidCap
	static const size_t kMargin[kTiers] = {512 * 1024, 256 * 1024, 256 * 1024, 192 * 1024};
	int tier = -1, last = 0;
	for (int t = 0; t < kTiers; t++) {
		if (!tiers[t].ok) continue;
		last = t;
		size_t left = 0;
		const bool fits = probeVideoRam(kMbW[t], kMbH[t], kCap[t], kVidCap[t], kMargin[t], &left);
		fprintf(stderr, "MPEG : essai %s : %s%s%s (RAM laissee au jeu %u Ko)\n", tiers[t].label, fits ? "blocs obtenus" : "refusee",
			fits ? "" : " : ", fits ? "" : g_probeWhy, (unsigned)(left / 1024));
		if (fits) { tier = t; break; }
	}
	if (tier < 0) tier = last;
	fprintf(stderr, "MPEG : RAM libre %u Ko ; video %s (pleine %s, grande %s, moyenne %s, reduite %s)\n",
		(unsigned)(freeRam / 1024), tiers[tier].label, tiers[0].ok ? "presente" : "absente",
		tiers[1].ok ? "presente" : "absente", tiers[2].ok ? "presente" : "absente", tiers[3].ok ? "presente" : "absente");
	snprintf(path, sizeof path, "%s", tiers[tier].path);
	// son : <nom>.dca a cote de la video (tools/emi_pss.py dca), le meme pour <nom>_2.mpg ...
	char dca[128];
	snprintf(dca, sizeof dca, "%s%s.dca", root, base);
	const bool hasDca = fileExists(dca);
	fprintf(stderr, "MPEG : %s remplace %s.m4b (son %s)\n", path, base, hasDca ? dca : "absent");
	// comparaison de reglages si <nom>_2.mpg existe : ecran de mesures et journal sur la carte SD a la fin
	char path2[128];
	snprintf(path2, sizeof path2, "%s%s_2.mpg", root, base);
	const bool compare = fileExists(path2);
	// sous-titres : ceux du Bink (en-tete SMUSH de <nom>.m4b), si le jeu les demande pour cette video
	static DcSubEntry subList[160];
	double subFps = 0;
	const bool subWanted = dcSubWanted();
	const int nSub = subWanted ? dcSubLoad(name, subList, 160, &subFps) : 0;
	if (!subWanted) fprintf(stderr, "MPEG sous-titres : non demandes par le jeu\n");
	else if (nSub < 0) fprintf(stderr, "MPEG sous-titres : %s.m4b introuvable\n", base);
	else fprintf(stderr, "MPEG sous-titres : %d (images du Bink a %.3f i/s)\n", nSub, subFps);
	// Jeu normal : la video joue dans son propre fil, le jeu continue (scripts cales sur l'heure de la video, sons
	// des scripts pendant la video, pas de rattrapage de 90 s d'animations a la fin)
	if (allowAsync && !compare) {
		if (startAsync(path, hasDca ? dca : nullptr, nSub, subList, subFps)) return 2;
		for (int t = tier + 1; t < kTiers; t++) { // refusee (RAM, VRAM) : taille suivante
			if (!tiers[t].ok) continue;
			fprintf(stderr, "MPEG : %s impossible, essai de %s\n", path, tiers[t].path);
			if (startAsync(tiers[t].path, hasDca ? dca : nullptr, nSub, subList, subFps)) return 2;
		}
		dcMusicSuspend(false);
		return 1; // echec : video sautee (pas de Bink)
	}
	if (allowAsync) dcMusicSuspend(false); // comparaison (lecture bloquante) : musique rendue tout de suite
	bool cancelled = false, any = false;
	g_armed = false;
	// Chaque video une fois (<nom>.mpg puis <nom>_2.mpg ...) : sans copie, DMA, 5 textures, saut des images B en cas
	// de retard. START/A passe seulement la lecture en cours. Empreintes comparees au PC si le fichier est celui des
	// empreintes de reference (intro_a.mpg -bf 1, 1,8 Mb/s).
	// label, saut, sans copie, DMA, textures, tampon, muet, synchrone, sans conversion
	static const Mode kMode = {"", true, true, true, kVramMax, false, false, false, false};
	for (int k = 1; k <= 9; k++) {
		if (k > 1) snprintf(path, sizeof path, "%s%s_%d.mpg", root, base, k); // k == 1 : la taille choisie

		if (k > 1 && !fileExists(path)) break;
		unsigned skipped = 0;
		cancelled = false;
		SubTrack subs;
		if (nSub > 0 && subFps > 0) { subs.e = subList; subs.n = nSub; subs.fps = subFps; }
		// son decode par la puce son (essai du 26/11 sur console : propre, 0,5 % du processeur contre 4 %)
		const bool audioHw = true;
		// <nom>_2.mpg ... : sans saut d'images B (comparaison : une image en retard s'affiche en retard, la video
		// rattrape ensuite le son)
		const bool allowSkip = k == 1;
		fprintf(stderr, "MPEG %s : saut des images B %s\n", path, allowSkip ? "permis" : "interdit");
		if (playOne(path, hasDca ? dca : nullptr, audioHw, subs, cancelled, allowSkip, skipped, kMode)) any = true;
		while (cancelled && buttonsDown()) thd_sleep(10); // bouton relache avant la suite
		g_armed = false;
	}
	if (compare) {
		for (int i = 0; i < g_screenN; i++)
			fprintf(stderr, "MPEG ECRAN %s\n", g_screen[i]); // mesures de l'ecran de fin dans le journal...
		dc_log_save_sd();                                    // ... et journal sur la carte SD si elle est la
		showScreen();
	}
	g_screenN = 0;
	dcVidKeepFlush();
	dcVidSlackFree();
	return any ? 1 : 0;
}

bool dcMpegPlay(const char *name) { return mpegStart(name, false) != 0; }

// ---- Video en fond ----
void *asyncMain(void *) {
	Async &a = g_as;
	bool cancelled = false;
	unsigned skipped = 0;
	SubTrack none; // sous-titres : publies par le moteur (dcMpegTick)
	static const Mode kModeA = {"", true, true, true, kVramMax, false, false, false, false};
	const bool ok = playOne(a.path, a.hasDca ? a.dca : nullptr, true, none, cancelled, true, skipped, kModeA, &a);
	if (!ok) a.failed = true;
	if (!a.readyDone) { a.readyDone = true; sem_signal(&a.ready); }
	fprintf(stderr, "MPEG en fond : fin%s (%u ms)\n", cancelled ? " (passee)" : "",
		(unsigned)(timer_ms_gettime64() - a.t0));
	a.state = 2;
	return nullptr;
}

// Fil du moteur : fin de la video (arret demande si stop), ressources rendues, PVR et sons rendus au jeu
void finishAsync(bool stop) {
	Async &a = g_as;
	if (!a.state) return;
	if (stop) a.stopReq = true;
	if (a.thd) thd_join(a.thd, nullptr);
	a.thd = nullptr;
	thd_set_prio(thd_get_current(), a.enginePrio);
	mutex_lock(&a.subMtx);
	a.nq = 0;
	mutex_unlock(&a.subMtx);
	a.subs.clear();
	a.subs.reap(true); // le fil de la video a fini son dernier rendu (pvr_wait_render_done)
	if (a.subs.n)
		fprintf(stderr, "MPEG sous-titres montres : %u sur %d ; preparation des textes %u ms en tout, max %u ms ; %u refaits\n",
			a.subs.shownCount, a.subs.n, (unsigned)(a.subs.createUs / 1000), (unsigned)(a.subs.createMax / 1000), a.subs.retries);
	for (int i = 0; i < a.vN; i++) pvr_mem_free(a.vtex[i]);
	a.vN = 0;
	dcPvrHold(false);
	if (a.audioHeld) dcGameAudioHold(false);
	a.audioHeld = false;
	dcMusicSuspend(false); // musique : anneau repris par son fil son au prochain appel

	sem_destroy(&a.ready);
	a.state = 0;
	dcVidKeepFlush(); // 06/12 : blocs gardes par l'essai et pas repris (echec, ou video finie)
	dcVidSlackFree();
}

bool startAsync(const char *path, const char *dca, int nSub, const DcSubEntry *subList, double subFps) {
	finishAsync(true); // video precedente encore la (ne devrait pas arriver)
	Async &a = g_as;
	snprintf(a.path, sizeof a.path, "%s", path);
	a.hasDca = dca != nullptr;
	if (dca) snprintf(a.dca, sizeof a.dca, "%s", dca);
	a.stopReq = false; a.readyDone = false; a.failed = false;
	a.shownT = -1; a.clockMs = 0; a.vN = 0; a.nq = 0; a.scenes = 0;
	a.subs = SubTrack();
	if (nSub > 0 && subFps > 0) { a.subs.e = subList; a.subs.n = nSub; a.subs.fps = subFps; }
	a.subs.scenes = &a.scenes;
	a.subs.reserveBytes = a.subs.n ? 160 * 1024 : 0; // prise apres la VRAM de la video (le fil l'attend plus bas)
	static bool mtxOk = false;
	if (!mtxOk) { mutex_init(&a.subMtx, MUTEX_TYPE_NORMAL); mtxOk = true; }
	sem_init(&a.ready, 0);
	dcPvrHold(true); // scene du moteur terminee ; il ne soumet plus rien
	// au moins 2 textures de video (600 Ko) + marge + reserve des sous-titres : sinon la video ne demarrait pas (menu
	// des cinematiques : VRAM prise par le menu ; le Bink, reduit a ses en-tetes, ne peut plus prendre le relais)
	// 05/12 (journal 002, tribunal : 2 textures seulement) : place pour 4 textures de la taille choisie (decor
	// evince au besoin, recharge apres la video), 2 de 600 Ko au moins comme avant
	{
		int vw = 640, vh = 480;
		if (strstr(path, "_g.mpg")) { vw = 512; vh = 384; }
		else if (strstr(path, "_m.mpg")) { vw = 448; vh = 336; }
		else if (strstr(path, "_p.mpg")) { vw = 320; vh = 240; }
		const size_t four = 4 * (size_t)vidTexBytes(vw, vh);
		dcPvrMakeRoom((four > 2 * 600 * 1024 ? four : 2 * 600 * 1024) + 512 * 1024 + 160 * 1024);
	}
	a.audioHeld = a.hasDca;
	if (a.audioHeld) dcGameAudioHold(true);
	kthread_t *self = thd_get_current();
	a.enginePrio = self->prio;
	a.t0 = timer_ms_gettime64();
	a.state = 1;
	kthread_attr_t attr = {};
	attr.stack_size = 64 * 1024;
	attr.prio = PRIO_DEFAULT; // affichage a l'heure : devant le decodage (PRIO_DEFAULT + 2) et le moteur
	attr.label = "mpeg ecran";
	dcVidSlackFree(); // 06/12 : place gardee par l'essai pour la pile de ce fil
	a.thd = thd_create_ex(&attr, asyncMain, nullptr);
	if (!a.thd) {
		// 06/12 (journal 037 : melt_m refusee ici avec 5,4 Mo libres, repli sur melt_p) : pile de 64 Ko introuvable
		// d'un seul tenant entre les blocs gardes par l'essai ; ces blocs rendus, nouvel essai (le decodeur les
		// redemandera lui-meme)
		const size_t f0 = emiHeapFreeBytes();
		dcVidKeepFlush();
		a.thd = thd_create_ex(&attr, asyncMain, nullptr);
		fprintf(stderr, "MPEG : fil de la video refuse (%u Ko libres) ; blocs de l'essai rendus (%u Ko libres) : %s\n",
			(unsigned)(f0 / 1024), (unsigned)(emiHeapFreeBytes() / 1024), a.thd ? "fil cree" : "toujours refuse");
	}
	if (!a.thd) {
		fprintf(stderr, "MPEG : fil de la video impossible\n");
		a.state = 2;
		finishAsync(false);
		return false;
	}
	sem_wait(&a.ready); // VRAM et RAM prises par le fil (pvr_mem : un seul fil a la fois)
	if (a.failed) {
		finishAsync(false);
		return false;
	}
	if (g_dcVidKeepHits)
		fprintf(stderr, "MPEG : %u blocs de l'essai repris par le decodeur et le lecteur\n", (unsigned)g_dcVidKeepHits);
	g_dcVidKeepHits = 0;
	dcVidKeepFlush(); // plans de l'essai non repris : rendus au jeu
	a.subs.takeReserve(); // fil du moteur, VRAM de la video deja prise
	// moteur au niveau du decodage (tour de role) : ni l'un ni l'autre ne peut affamer l'autre (le moteur tient des
	// verrous : disque, mixeur) ; il dort 45 ms par image pendant la video
	thd_set_prio(self, PRIO_DEFAULT + 2);
	fprintf(stderr, "MPEG %s : en fond, le jeu continue\n", path);
	return true;
}

} // namespace

// patch mpegasync (movie.cpp), fil du moteur, a chaque passage du minuteur de la video : sous-titres, heure de la
// video (ms, pour les scripts) ; 0 quand la video est finie (tout est rendu au jeu)
int dcMpegTick(int *ms) {
	Async &a = g_as;
	if (!a.state) return 0;
	if (ms) *ms = a.clockMs;
	if (a.audioHeld) dcGameAudioTick();
	if (a.subs.n) {
		const double t = a.shownT;
		if (t >= 0) {
			a.subs.update(t);
			mutex_lock(&a.subMtx);
			a.nq = a.subs.nq;
			for (int i = 0; i < a.nq; i++) a.q[i] = a.subs.q[i];
			mutex_unlock(&a.subMtx);
		}
		a.subs.reap(false);
	}
	if (a.state == 2) {
		finishAsync(false);
		return 0;
	}
	return 1;
}

// patch mpegasync : arret (Echap, autre video, chargement de partie)
void dcMpegStop() { finishAsync(true); }

// appele par dc_main au demarrage
void dcMpegInit() {
	g_dcMpegHook = dcMpegPlay;
	g_dcMpegStartHook = [](const char *name) { return mpegStart(name, true); };
}
