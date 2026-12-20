#define _GNU_SOURCE 1
// Fonctions de mesure PC (emi_measure.cpp) : sans effet sur Dreamcast.
// Reperes de blocage a l'ecran (dc_console.cpp, actifs si /sd/emi_reperes.txt existe)
extern "C" volatile int g_dcCrumbOn;
extern "C" void dc_crumb_draw(int slot, int code);
extern "C" int dc_crumb_main();
#define DC_CRUMB(s, c) do { if (g_dcCrumbOn) dc_crumb_draw((s), (c)); } while (0)
namespace Grim {
class EMIModel;
void emiHook() {}
void emiHeapMark(const char *) {}
void emiDumpUpdate() {}
void emiModelTrack(const EMIModel *, int) {}
}

// access() absent de newlib/KOS (utilise par le backend de fichiers POSIX)
#include <sys/stat.h>
#include <malloc.h>
#include <unistd.h>
#include <stdint.h>
extern "C" int access(const char *path, int mode) {
	struct stat st;
	(void)mode;
	return stat(path, &st);
}

// ---- E/S disque : le GD-ROM (fs_iso9660) coute une commande (cherche + latence) par lecture ----
// ScummVM lit les archives .lab par milliers de petites lectures a des positions eparpillees (2 a 3 octets, avec un
// fseek avant chacune) : mesure sous Flycast, le fil principal passe ~100 % de son temps dans fread.
// fopen est intercepte a l'edition de liens (-Wl,--wrap=fopen) : les fichiers ouverts en lecture passent par un flux
// "cookie" qui lit le disque par pages alignees de 64 Ko ; une lecture dans la page courante est un simple memcpy,
// un fseek ne vide plus rien.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/stat.h>
#include <kos.h>
extern "C" FILE *__real_fopen(const char *path, const char *mode);

extern "C" volatile uint32_t g_ioLockWaitMs; // dc_backend.cpp (rapport ATTENTE)

extern volatile int g_dcTraceOn; // dc_console.cpp : trace du chargement des decors (build EMI_TRACE=1)
namespace {
// Reservoir commun de pages (LRU) partage par tous les fichiers ouverts : 8 x 32 Ko = 256 Ko.
// Tampons alignes sur 32 octets : fs_iso9660 peut alors lire en DMA plusieurs secteurs d'un coup (mode flux)
// au lieu d'un secteur par commande (~16 ms / 2 Ko mesure sous Flycast avec un tampon non aligne).
// Pages gardees apres fermeture pour les fichiers du disque (cle = chemin + taille) : un son relu (flechettes,
// bougies...) ou une archive rouverte (dcraw.m4b, ~35 ouvertures par 10 s au bar, log 027) est servi depuis la RAM.
// 8 pages toujours, jusqu'a 24 (768 Ko) seulement s'il reste de la place dans le tas.
const size_t kPage = 32 * 1024;
const int kPages = 24;
const int kPagesMin = 8;
const size_t kPagesReserve = 2560 * 1024; // marge laissee au jeu avant d'agrandir le reservoir
struct DiskCookie {
	int fd;
	off_t pos, size;
	off_t fdpos; // position reelle du descripteur (evite un lseek, qui couperait le flux DMA)
	int stat;    // entree de g_fileStats (-1 : aucune)
	uint32_t key; // identite du fichier pour le reservoir (bit haut : fichier hors disque, pages oubliees a la fermeture)
	bool stream;  // musique / voix lues d'un bout a l'autre une seule fois : une page au plus dans le reservoir
	char nm[28];  // 13/12 (journal 017 : 55 flux disque ouverts, en hausse) : fin du chemin, pour "IO flux ouverts"
	uint32_t openMs; // heure d'ouverture (ms)
};
// 13/12 : flux disque ouverts (pour le rapport IO, toutes les 10 s), sous g_ioLock
DiskCookie *g_liveCookies[160];
int g_nLiveCookies = 0;
// Cache des costumes : fonction globale (hors de l'espace de noms anonyme) pour etre visible depuis actor.cpp.
} // namespace
// Memoire encore disponible pour malloc : trous du tas + marge au-dessus (jusqu'a la fin des 16 Mo). Sert au cache
// des costumes (actor.cpp, patch costcache) pour ne rien garder quand la RAM est basse.
// 01/12 : compteur du tas (dc_heap.cpp) au lieu de mallinfo, qui parcourt tout le tas sous le verrou de malloc
// (40 % du processeur apres un chargement, son en boucle)
extern "C" size_t dc_heap_free_bytes();
extern "C" void dc_heap_stats(uint32_t *used, uint32_t *freeIn, uint32_t *room);
size_t emiHeapFreeBytes() {
	return dc_heap_free_bytes();
}
extern "C" void dc_heap_tick(); // dc_heap.cpp : reserve de secours
namespace {
// Diagnostic "IO fichier" : octets lus sur le disque et ouvertures par fichier, sur 10 s (qui lit 9 Mo en marchant ?)
struct FileStat { char name[40]; uint32_t bytes, cmds, opens; };
FileStat g_fileStats[48];
int g_nFileStats = 0;
int fileStatFor(const char *path) {
	const char *n = path;
	if (!strncmp(n, "/cd/EMI/", 8)) n += 8;
	else if (!strncmp(n, "/cd/", 4)) n += 4;
	const size_t l = strlen(n);
	if (l >= sizeof g_fileStats[0].name) n += l - (sizeof g_fileStats[0].name - 1); // garde la fin du chemin
	for (int i = 0; i < g_nFileStats; i++)
		if (!strcmp(g_fileStats[i].name, n)) return i;
	int i = g_nFileStats;
	if (i >= 48) { // plein : on recycle la moins lue
		i = 0;
		for (int j = 1; j < 48; j++) if (g_fileStats[j].bytes < g_fileStats[i].bytes) i = j;
	} else g_nFileStats++;
	strncpy(g_fileStats[i].name, n, sizeof g_fileStats[i].name - 1);
	g_fileStats[i].name[sizeof g_fileStats[i].name - 1] = 0;
	g_fileStats[i].bytes = g_fileStats[i].cmds = g_fileStats[i].opens = 0;
	return i;
}
struct Page {
	uint32_t key; // 0 : libre
	bool busy;    // en cours de lecture hors verrou (patch iounlock) : ni reprise ni servie
	off_t start;
	size_t len;
	uint32_t last;
	unsigned char *buf;
};
Page g_pages[kPages];
uint32_t g_tick = 0;
uint64_t g_ioBytes = 0, g_ioMs = 0, g_ioCmds = 0, g_ioHits = 0, g_ioLast = 0;

void ioReport(uint64_t now) {
	if (!g_ioLast) g_ioLast = now;
#ifdef EMI_QUIET
	return;
#endif
	if (now - g_ioLast >= 10000) {
		dc_heap_tick();
		if (g_ioCmds)
			fprintf(stderr, "IO disque : %u lectures (%u Ko) en %u ms ; %u lectures servies par le cache\n",
			        (unsigned)g_ioCmds, (unsigned)(g_ioBytes / 1024), (unsigned)g_ioMs, (unsigned)g_ioHits);
		{ // RAM : tas utilise, trous libres dans le tas, marge au-dessus du tas (jusqu'a la fin des 16 Mo)
			uint32_t used = 0, freeIn = 0, room = 0;
			dc_heap_stats(&used, &freeIn, &room); // juste recale par dc_heap_tick
			fprintf(stderr, "RAM tas %u Ko utilises, %u Ko libres dans le tas, %u Ko au-dessus\n",
			        (unsigned)(used / 1024), (unsigned)(freeIn / 1024), (unsigned)(room / 1024));
		}
		if (g_nLiveCookies > 8) { // 13/12 : qui garde des flux ouverts ? (par nom, avec l'age du plus ancien)
			struct G { const char *nm; int n; uint32_t oldest; };
			G g[12];
			int ng = 0;
			for (int i = 0; i < g_nLiveCookies; i++) {
				const DiskCookie *k = g_liveCookies[i];
				int j = 0;
				while (j < ng && strcmp(g[j].nm, k->nm)) j++;
				if (j == ng) {
					if (ng == 12) continue;
					g[ng].nm = k->nm; g[ng].n = 0; g[ng].oldest = k->openMs; ng++;
				}
				g[j].n++;
				if (k->openMs < g[j].oldest) g[j].oldest = k->openMs;
			}
			char line[400];
			int l = snprintf(line, sizeof line, "IO flux ouverts : %d ;", g_nLiveCookies);
			for (int j = 0; j < ng && l < (int)sizeof line - 48; j++)
				l += snprintf(line + l, sizeof line - l, " %s x%d (%u s)", g[j].nm, g[j].n, (unsigned)((now - g[j].oldest) / 1000));
			fprintf(stderr, "%s\n", line);
		}
		if (g_ioBytes > 1024 * 1024) { // plus d'1 Mo lu : les fichiers les plus lus
			for (int r = 0; r < 6; r++) {
				int best = -1;
				for (int i = 0; i < g_nFileStats; i++)
					if (g_fileStats[i].bytes && (best < 0 || g_fileStats[i].bytes > g_fileStats[best].bytes)) best = i;
				if (best < 0) break;
				FileStat &f = g_fileStats[best];
				fprintf(stderr, "IO fichier %s : %u Ko en %u lectures, %u ouvertures\n", f.name, (unsigned)(f.bytes / 1024),
				        (unsigned)f.cmds, (unsigned)f.opens);
				f.bytes = 0;
			}
		}
		for (int i = 0; i < g_nFileStats; i++) g_fileStats[i].bytes = g_fileStats[i].cmds = g_fileStats[i].opens = 0;
		g_ioBytes = g_ioMs = g_ioCmds = g_ioHits = 0;
		g_ioLast = now;
	}
}

extern mutex_t g_ioLock;
uint32_t g_dropGen = 0; // dcIoDropPages : pages lues pendant un abandon non gardees
void ioRelock() {
	if (mutex_trylock(&g_ioLock) == 0) return;
	const uint64_t t0 = timer_ms_gettime64();
	mutex_lock(&g_ioLock);
	g_ioLockWaitMs += (uint32_t)(timer_ms_gettime64() - t0);
}
// Patch iounlock (log 041 : le fil du jeu attendait le verrou pendant que le mixeur lisait une voix sur le disque,
// alors que ses propres lectures sont presque toutes servies par le reservoir) : la lecture disque se fait verrou
// relache ; seuls le reservoir et les compteurs restent proteges. Appele verrou tenu, rendu verrou tenu.
// Patch iopoll (log 015 : ~10 % des echantillons de la phase moteur au bar dans thd_poll) : pendant une lecture,
// cdrom_read_sectors_dma_irq de KOS attend en boucle (thd_poll + thd_pass) que le lecteur accepte puis commence la
// commande. Le fil du son, plus prioritaire que le jeu, lit les voix et la musique : thd_pass ne cede qu'aux fils
// de priorite egale ou superieure, le jeu restait fige pendant toute l'attente. Le fil qui lit passe a la priorite
// du jeu le temps de la lecture : il partage alors le processeur au lieu de le prendre (anneaux de 0,74 s : une
// lecture un peu plus lente ne fait pas de trou).
ssize_t diskRead(DiskCookie *k, off_t at, void *dst, size_t n) {
	const uint64_t t0 = timer_ms_gettime64();
	mutex_unlock(&g_ioLock);
	kthread_t *const self = thd_get_current();
	const prio_t oldPrio = self->prio;
	if (oldPrio < PRIO_DEFAULT) thd_set_prio(self, PRIO_DEFAULT);
	if (k->fdpos != at) { lseek(k->fd, at, SEEK_SET); k->fdpos = at; }
	DC_CRUMB(1, 5);
	const ssize_t r = read(k->fd, dst, n);
	DC_CRUMB(1, 0);
	if (oldPrio < PRIO_DEFAULT) thd_set_prio(self, oldPrio);
	if (r > 0) k->fdpos += r;
	const uint64_t t1 = timer_ms_gettime64();
	{
		if (::g_dcTraceOn) // dc_console.cpp (build EMI_TRACE=1)
			fprintf(stderr, "IO lecture %s @%u %u o -> %d en %u ms (%s)\n", k->stat >= 0 ? g_fileStats[k->stat].name : "?",
				(unsigned)at, (unsigned)n, (int)r, (unsigned)(t1 - t0), self->label);
	}
	ioRelock();
	if (r > 0) g_ioBytes += r;
	if (k->stat >= 0) { g_fileStats[k->stat].cmds++; if (r > 0) g_fileStats[k->stat].bytes += (uint32_t)r; }
	g_ioMs += t1 - t0; g_ioCmds++;
	ioReport(t1);
	return r;
}

Page *findPage(DiskCookie *k, off_t start) {
	for (int i = 0; i < kPages; i++)
		if (g_pages[i].key == k->key && g_pages[i].start == start) return &g_pages[i];
	return nullptr;
}

Page *loadPage(DiskCookie *k, off_t start) {
	Page *v = nullptr;
	// Flux (log 028 : musique et voix chassaient les bruitages du reservoir) : deux pages au plus par flux, la plus
	// ancienne des deux est reprise
	if (k->stream) {
		int n = 0; Page *old = nullptr;
		for (int i = 0; i < kPages; i++) {
			Page &p = g_pages[i];
			if (!p.buf || p.key != k->key) continue;
			n++;
			if (!old || (int32_t)(p.last - old->last) < 0) old = &p;
		}
		if (n >= 2) v = old;
	}
	for (int i = 0; i < kPages && !(k->stream && v); i++) {
		Page &p = g_pages[i];
		if (p.busy) continue; // lue par un autre fil (patch iounlock)
		if (!p.buf) {
			if (i >= kPagesMin && v && emiHeapFreeBytes() < kPagesReserve) break; // RAM juste : on recycle
			p.buf = (unsigned char *)aligned_alloc(32, kPage);
			if (!p.buf) break;
			p.key = 0;
		}
		if (!v || !p.key || (v->key && (int32_t)(p.last - v->last) < 0)) v = &p;
		if (!p.key) break;
	}
	if (!v) return nullptr;
	v->key = 0;
	v->busy = true;
	const uint32_t gen = g_dropGen;
	const ssize_t r = diskRead(k, start, v->buf, kPage);
	v->busy = false;
	if (r <= 0) return nullptr;
	v->key = gen == g_dropGen ? k->key : 0; // abandon pendant la lecture : servie une fois, pas gardee
	v->start = start; v->len = (size_t)r;
	return v;
}

// Le mixeur (fil du son) lit les voix et les sons depuis le disque en meme temps que le moteur : le reservoir de
// pages et les compteurs sont partages, d'ou ce verrou.
mutex_t g_ioLock = RECURSIVE_MUTEX_INITIALIZER;
struct IoLock {
	IoLock() {
		if (mutex_trylock(&g_ioLock) == 0) return;
		const uint64_t t0 = timer_ms_gettime64(); // verrou tenu par un autre fil (son, musique) : attente mesuree
		mutex_lock(&g_ioLock);
		g_ioLockWaitMs += (uint32_t)(timer_ms_gettime64() - t0);
	}
	~IoLock() { mutex_unlock(&g_ioLock); }
};

ssize_t ckRead(void *c, char *dst, size_t n) {
	DiskCookie *k = (DiskCookie *)c;
	size_t done = 0;
	while (done < n && k->pos < k->size) {
		// Verrou pris par morceau (au plus 64 Ko) : une grosse lecture du jeu ne bloque pas longtemps le fil audio
		IoLock lock;
		const size_t want = n - done;
		// Grosse lecture alignee : directement dans la destination (DMA si la destination est alignee sur 32)
		if (want >= kPage && (k->pos & 2047) == 0 && (((uintptr_t)(dst + done)) & 31) == 0) {
			// 02/12 : 32 Ko au plus par lecture (log : savedict2.bin de 64 Ko lu en une lecture de 62 Ko -> iso_read de
			// KOS attend sans fin dans thd_poll, lecteur bloque aussi pour la musique ; toutes les autres lectures du jeu
			// font 32 Ko)
			const size_t chunk = want > 32768 ? 32768 : (want & ~(size_t)2047);
			const ssize_t r = diskRead(k, k->pos, dst + done, chunk);
			if (r <= 0) break;
			k->pos += r; done += r;
			continue;
		}
		const off_t start = k->pos & ~(off_t)(kPage - 1);
		Page *p = findPage(k, start);
		if (p) g_ioHits++;
		else if (!(p = loadPage(k, start))) break;
		p->last = ++g_tick;
		const size_t off = (size_t)(k->pos - start);
		if (off >= p->len) break;
		size_t m = p->len - off; if (m > want) m = want;
		memcpy(dst + done, p->buf + off, m);
		k->pos += m; done += m;
	}
	return (ssize_t)done;
}

ssize_t ckWrite(void *, const char *, size_t) { errno = EBADF; return -1; }

int ckSeek(void *c, off_t *offset, int whence) {
	DiskCookie *k = (DiskCookie *)c;
	off_t np = *offset;
	if (whence == SEEK_CUR) np += k->pos;
	else if (whence == SEEK_END) np += k->size;
	if (np < 0) { errno = EINVAL; return -1; }
	k->pos = np; *offset = np;
	return 0;
}

volatile int g_cookiesOpen = 0; // 13/12 : flux disque ouverts (rapport FOPEN refuse)
int ckClose(void *c) {
	IoLock lock;
	DiskCookie *k = (DiskCookie *)c;
	g_cookiesOpen--;
	for (int i = 0; i < g_nLiveCookies; i++) // 13/12 : retire des flux ouverts
		if (g_liveCookies[i] == k) { g_liveCookies[i] = g_liveCookies[--g_nLiveCookies]; break; }
	if (k->key & 0x80000000u) // fichier hors disque (sauvegarde...) : peut changer, pages oubliees
		for (int i = 0; i < kPages; i++) if (g_pages[i].key == k->key) g_pages[i].key = 0;
	close(k->fd);
	free(k);
	return 0;
}
}

// Debut d'une video (dc_mpeg.cpp) : pages du cache disque au-dela des kPagesMin premieres rendues au tas (512 Ko
// au plus) ; le reservoir se reforme ensuite quand la RAM le permet (loadPage). Rend les octets liberes.
extern "C" size_t dcIoReleasePages() {
	IoLock lock;
	size_t n = 0;
	for (int i = kPagesMin; i < kPages; i++) {
		Page &p = g_pages[i];
		if (!p.buf || p.busy) continue;
		free(p.buf);
		p.buf = nullptr;
		p.key = 0;
		n += kPage;
	}
	return n;
}

// 12/12 (journal 008, village du singe : new refuse avec 200 Ko libres) : dernier recours du gestionnaire de memoire
// epuisee (dc_console.cpp) et des refus Lua. Comme dcIoReleasePages, mais sans attendre le verrou (tenu par un autre
// fil, ou par ce fil au milieu d'une lecture : alors rien n'est rendu).
extern "C" size_t dcIoReleasePagesTry() {
	if (mutex_trylock(&g_ioLock) != 0) return 0;
	size_t n = 0;
	for (int i = kPagesMin; i < kPages; i++) {
		Page &p = g_pages[i];
		if (!p.buf || p.busy) continue;
		free(p.buf);
		p.buf = nullptr;
		p.key = 0;
		n += kPage;
	}
	mutex_unlock(&g_ioLock);
	return n;
}

// Pages du cache disque oubliees (replique au decodage suspect relue depuis le disque : patch voiceretry)
extern "C" void dcIoDropPages() {
	IoLock lock;
	for (int i = 0; i < kPages; i++) g_pages[i].key = 0;
	g_dropGen++;
}

// 13/12 (journal : "Can't create stream for file 'dcraw.m4b'" en boucle au village, meme apres 1,5 Mo rendus) :
// cause exacte d'un refus d'ouverture au journal (etape, errno, tas de newlib, descripteurs), 30 fois au plus.
// Les allocations internes de newlib/KOS non interceptees (aligned_alloc de fs_iso9660, FILE de fopencookie) ne
// peuvent prendre que le tas de newlib, pas les zones Lua ni la reserve de la sauvegarde : d'ou mallinfo.
extern "C" unsigned int dcLowMemoryRelease(const char *why); // dc_heap.cpp
static void fopenFail(const char *path, const char *step, int err) {
	static int n = 0;
	if (n >= 30) return;
	n++;
	const struct mallinfo mi = mallinfo();
	int fds = 0;
	for (int i = 0; i < FD_SETSIZE; i++) if (fd_table[i]) fds++;
	fprintf(stderr, "FOPEN refuse (%s) : %s, errno %d (%s) ; tas newlib %u Ko libres (arene %u Ko), %d descripteurs, "
	        "%d flux disque ouverts\n", step, path, err, strerror(err), (unsigned)(mi.fordblks / 1024),
	        (unsigned)(mi.arena / 1024), fds, (int)g_cookiesOpen);
}
// Lecture en flux du GD-ROM de fs_iso9660 (KOS 2.3) coupee : une lecture de moins de 32 octets sur le fichier en
// flux demande 32 octets au flux puis attend (thd_poll sans delai) qu'il les livre ; si le flux n'a plus rien a donner,
// l'attente ne finit jamais, avec le verrou iso_mutex tenu : lecteur de musique bloque, puis tout le jeu au premier
// acces disque (gel a chaque victoire au Monkey Kombat, journal f0fce058). L'edition des liens renvoie l'appel de
// iso_read ici (--wrap=cdrom_stream_start) ; un refus lui fait lire par secteurs (cache ou DMA directe), sans flux.
extern "C" int __wrap_cdrom_stream_start(int sector, int cnt, int dma) {
	(void)sector; (void)cnt; (void)dma;
	return -1;
}
extern "C" FILE *__wrap_fopen(const char *path, const char *mode) {
	if (mode[0] != 'r' || strchr(mode, '+'))
		return __real_fopen(path, mode);
	int fd = open(path, O_RDONLY);
	if (fd < 0) {
		const int e = errno;
		fopenFail(path, "open", e);
		if (e == ENOMEM && dcLowMemoryRelease("open d'un fichier")) fd = open(path, O_RDONLY);
		if (fd < 0) return NULL;
	}
	struct stat st;
	if (fstat(fd, &st) != 0 || S_ISDIR(st.st_mode)) { fopenFail(path, "fstat", errno); close(fd); errno = EISDIR; return NULL; }
	DiskCookie *k = (DiskCookie *)calloc(1, sizeof(DiskCookie));
	if (!k) { fopenFail(path, "calloc", errno); close(fd); return __real_fopen(path, mode); }
	k->fd = fd; k->size = st.st_size; k->fdpos = 0;
	{
		IoLock lock;
		k->stat = fileStatFor(path);
		static uint32_t uniq = 0;
		if (!strncmp(path, "/cd/", 4)) { // disque en lecture seule : meme chemin et meme taille = memes octets
			uint32_t h = 2166136261u;
			for (const char *c = path; *c; c++) h = (h ^ (unsigned char)*c) * 16777619u;
			h = (h ^ (uint32_t)st.st_size) * 16777619u;
			k->key = (h & 0x7fffffffu) | 1;
			k->stream = strstr(path, "/dcmus/") || strstr(path, "voice");
		} else
			k->key = 0x80000000u | (++uniq & 0x7fffffffu);
		g_fileStats[k->stat].opens++;
	}
	cookie_io_functions_t f = {ckRead, ckWrite, ckSeek, ckClose};
	FILE *fp = fopencookie(k, "r", f);
	if (!fp) { fopenFail(path, "fopencookie", errno); g_cookiesOpen++; ckClose(k); return __real_fopen(path, mode); }
	{
		IoLock lock;
		g_cookiesOpen++;
		const char *n = path; // 13/12 : flux ouverts suivis (fin du chemin)
		const size_t l = strlen(n);
		if (l >= sizeof k->nm) n += l - (sizeof k->nm - 1);
		strncpy(k->nm, n, sizeof k->nm - 1);
		k->openMs = (uint32_t)timer_ms_gettime64();
		if (g_nLiveCookies < (int)(sizeof g_liveCookies / sizeof g_liveCookies[0])) g_liveCookies[g_nLiveCookies++] = k;
	}
	setvbuf(fp, NULL, _IONBF, 0); // le cache de pages suffit : pas de second tampon stdio
	return fp;
}

// Microsecondes (mesures du rendu des modeles 3D, patch lightcull2) : timer_us_gettime64 est en ligne dans les
// en-tetes KOS recents, donc sans symbole a l'edition de liens pour le code de ScummVM qui ne les inclut pas.
extern "C" unsigned long long emiMicros(void) { return timer_us_gettime64(); }
