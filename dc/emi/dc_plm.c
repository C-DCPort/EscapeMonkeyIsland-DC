/* Decodeur MPEG-1 pl_mpeg (third_party/pl_mpeg, version Dreamcast de Dreamcast-Projects, MIT) : implementation. */
#define PL_MPEG_IMPLEMENTATION
#include "dc_plm.h"
#include <malloc.h>

size_t g_dcPlmBufCap = 128 * 1024; /* dc_plm.h */
size_t g_dcPlmVidCap = 128 * 1024; /* dc_plm.h */

/* dc_plm.h : images de la video dans le tas, sinon dans la reserve de la sauvegarde (alignement 16 de la reserve :
   bloc pris 48 octets plus grand, adresse rendue alignee sur 32, precedee d'une marque et de l'adresse du bloc). */
#include "dc_savemem.h"
unsigned int dcLowMemoryRelease(const char *why); /* dc_heap.cpp */
#define VID_PAD_MAGIC 0x56504144u
volatile unsigned g_dcVidArenaBytes = 0, g_dcVidArenaBlocks = 0;
#define VID_KEEP_MAX 64
static void *g_vidKeep[VID_KEEP_MAX];
static size_t g_vidKeepN[VID_KEEP_MAX];
volatile unsigned g_dcVidKeepHits = 0;
void dcVidKeep(void *p, size_t n) {
	n = (n + 31) & ~(size_t)31;
	for (int i = 0; i < VID_KEEP_MAX; i++)
		if (!g_vidKeep[i]) { g_vidKeep[i] = p; g_vidKeepN[i] = n; return; }
	dcVidFree(p);
}
void dcVidKeepFlush(void) {
	for (int i = 0; i < VID_KEEP_MAX; i++)
		if (g_vidKeep[i]) { void *p = g_vidKeep[i]; g_vidKeep[i] = 0; dcVidFree(p); }
}
void *dcVidAlloc(size_t n) {
	n = (n + 31) & ~(size_t)31;
	for (int i = 0; i < VID_KEEP_MAX; i++)
		if (g_vidKeep[i] && g_vidKeepN[i] == n) {
			void *k = g_vidKeep[i];
			g_vidKeep[i] = 0;
			g_dcVidKeepHits++;
			return k;
		}
	void *p = memalign(32, n);
	if (p) return p;
	/* journal 023 : memalign refuse (tas morcele, caches du moteur pleins) : caches rendus puis nouvel essai */
	if (dcLowMemoryRelease("video") && (p = memalign(32, n))) return p;
	uint8_t *o = (uint8_t *)dc_save_alloc(n + 48);
	if (!o) return 0;
	uint8_t *u = (uint8_t *)(((uintptr_t)o + 16 + 31) & ~(uintptr_t)31);
	((volatile uint32_t *)u)[-4] = VID_PAD_MAGIC;
	((volatile uint32_t *)u)[-3] = (uint32_t)(u - o); /* decalage jusqu'au bloc de la reserve */
	((volatile uint32_t *)u)[-2] = (uint32_t)n;
	g_dcVidArenaBytes += (unsigned)n;
	g_dcVidArenaBlocks++;
	return u;
}
void dcVidFree(void *p) {
	if (!p) return;
	if (dc_save_owns(p) && ((volatile uint32_t *)p)[-4] == VID_PAD_MAGIC) {
		void *o = (uint8_t *)p - ((volatile uint32_t *)p)[-3];
		((volatile uint32_t *)p)[-4] = 0;
		const unsigned n = ((volatile uint32_t *)p)[-2];
		g_dcVidArenaBytes = n <= g_dcVidArenaBytes ? g_dcVidArenaBytes - n : 0;
		if (g_dcVidArenaBlocks) g_dcVidArenaBlocks--;
		dc_save_free(o);
		return;
	}
	free(p);
}
volatile int g_dcPlmSqCopy = 0; /* 1 : copies du flux par store queues (ancien comportement, test) */
volatile uint64_t g_dcPlmReadUs, g_dcPlmReadMaxUs, g_dcPlmReadBytes;
volatile unsigned g_dcPlmReads;

/* Diagnostic des lectures (images fausses sur la console sous DreamShell, pas sous Flycast) :
   - verification : chaque bloc de 32 Ko de intro_a.mpg entierement couvert par une lecture est compare, tel que le
     processeur le voit juste apres fs_read, a son empreinte calculee sur PC (dc_mpeg_file.h) ;
   - tampon intermediaire (g_dcPlmBounce) : lecture dans un tampon a part (64 Ko + 4 Ko temoins apres), recopie
     ensuite ; un debordement de la lecture ecrit dans les temoins au lieu des donnees du decodeur. */
#include "dc_mpeg_file.h"
volatile int g_dcPlmVerify, g_dcPlmBounce;
volatile unsigned g_dcPlmVfyBlocks, g_dcPlmVfyBad, g_dcPlmVfyFirst, g_dcPlmOverruns;
static uint8_t *g_bounce;
#define DC_BOUNCE 65536
#define DC_CANARY 4096

static ssize_t dcReadOnce(file_t f, void *buf, size_t n) {
	if (!g_dcPlmBounce) return fs_read(f, buf, n);
	if (!g_bounce) g_bounce = (uint8_t *)memalign(32, DC_BOUNCE + DC_CANARY);
	if (!g_bounce) return fs_read(f, buf, n);
	size_t done = 0;
	while (done < n) {
		size_t want = n - done > DC_BOUNCE ? DC_BOUNCE : n - done;
		memset(g_bounce + want, 0xa5, DC_CANARY);
		ssize_t r = fs_read(f, g_bounce, want);
		for (int i = 0; i < DC_CANARY; i++)
			if (g_bounce[want + i] != 0xa5) { g_dcPlmOverruns++; break; }
		if (r <= 0) return done ? (ssize_t)done : r;
		memcpy((uint8_t *)buf + done, g_bounce, (size_t)r);
		done += (size_t)r;
		if ((size_t)r < want) break;
	}
	return (ssize_t)done;
}

/* Lecture anticipee par blocs de 64 Ko, dans un fil a part : pl_mpeg demande des tailles quelconques (place libre de
   son anneau) ; le disque ne voit que des lectures de 64 Ko a des positions qui restent alignees, pl_mpeg est servi
   par copie (230 Ko/s : negligeable). Deux tampons : le fil de decodage consomme l'un pendant que le fil lecteur
   (priorite au-dessus du decodage, bloque presque tout le temps dans le lecteur) remplit l'autre. Le decodage ne
   s'arrete plus pendant les lectures (thd_poll : ~5 % de son temps sur la console). Un seul fichier a la fois ; le
   fil lecteur est le seul a lire le fichier tant qu'une lecture est en cours (attendue avant seek/close). */
#define DC_RA 65536
static file_t g_raFile = FILEHND_INVALID;
static uint8_t *g_raBuf, *g_raNext;
static size_t g_raPos, g_raLen;
static off_t g_raBase;                 /* position dans le fichier de g_raBuf[0] */
static volatile int g_raState;         /* tampon g_raNext : 0 vide, 1 en lecture, 2 pret */
static volatile ssize_t g_raNextLen;
static semaphore_t g_raReq, g_raDone;
static kthread_t *g_raThread;
volatile unsigned g_dcPlmReadWaits;    /* fois ou le decodage a du attendre le disque */
volatile uint64_t g_dcPlmRaUs, g_dcPlmRaMaxUs; /* duree des lectures du fil lecteur (demande -> fin) */
volatile unsigned g_dcPlmYields;

/* Appele par pl_mpeg apres chaque tranche (30 par image). Le lecteur de KOS attend le GD-ROM (ou l'emulation du
   chargeur ISO de DreamShell) par thd_poll : la fonction de test n'est appelee qu'a chaque passage dans
   l'ordonnanceur, soit 100 fois par seconde pendant que le decodage calcule. Journal 004 : 179 attentes du disque
   sur 402 lectures, 15 ms en moyenne = une lecture entiere, comme si elle n'avancait pas pendant le decodage. Ceder
   le processeur entre deux tranches pendant une lecture fait passer l'ordonnanceur ~600 fois par seconde. */
void dcPlmSliceHook(void) {
	if (g_raState == 1) {
		g_dcPlmYields++;
		thd_pass();
	}
}

static void *raThread(void *arg) {
	(void)arg;
	for (;;) {
		sem_wait(&g_raReq);
		const uint64_t a = timer_us_gettime64();
		const ssize_t r = dcReadOnce(g_raFile, g_raNext, DC_RA);
		const uint64_t d = timer_us_gettime64() - a;
		g_dcPlmRaUs += d;
		if (d > g_dcPlmRaMaxUs) g_dcPlmRaMaxUs = d;
		g_dcPlmReads++;
		g_raNextLen = r;
		g_raState = 2;
		sem_signal(&g_raDone);
	}
	return NULL;
}

static int raInit(void) {
	if (g_raThread) return 1;
	if (!g_raBuf) g_raBuf = (uint8_t *)memalign(32, DC_RA);
	if (!g_raNext) g_raNext = (uint8_t *)memalign(32, DC_RA);
	if (!g_raBuf || !g_raNext) return 0;
	sem_init(&g_raReq, 0);
	sem_init(&g_raDone, 0);
	kthread_attr_t attr;
	memset(&attr, 0, sizeof attr);
	attr.create_detached = 1;
	attr.stack_size = 16 * 1024;
	attr.prio = PRIO_DEFAULT + 1; /* au-dessus du fil de decodage (+2), sous l'affichage */
	attr.label = "mpeg lecture";
	g_raThread = thd_create_ex(&attr, raThread, NULL);
	return g_raThread != NULL;
}

/* attend la lecture en cours eventuelle, puis oublie le tampon anticipe */
static void raDrain(void) {
	if (g_raState != 0) sem_wait(&g_raDone); /* chaque demande poste exactement un signal : le consommer */
	g_raState = 0;
}

static void raRequest(void) {
	g_raState = 1;
	sem_signal(&g_raReq);
}

static void raAttach(file_t f) {
	if (g_raFile == f) return;
	raDrain();
	g_raFile = f;
	g_raPos = g_raLen = 0;
	g_raBase = fs_tell(f);
}

off_t dcPlmSeek(file_t f, off_t off, int whence) {
	raDrain();
	const off_t r = fs_seek(f, off, whence);
	g_raFile = f;
	g_raPos = g_raLen = 0;
	g_raBase = r >= 0 ? r : fs_tell(f);
	return r;
}

off_t dcPlmTell(file_t f) {
	if (f == g_raFile) return g_raBase + (off_t)g_raPos;
	return fs_tell(f);
}

int dcPlmClose(file_t f) {
	if (f == g_raFile) {
		raDrain();
		g_raFile = FILEHND_INVALID;
		g_raPos = g_raLen = 0;
		/* tampons et fil gardes pour la video suivante (128 Ko) */
	}
	return fs_close(f);
}

ssize_t dcPlmRead(file_t f, void *buf, size_t n) {
	const uint64_t a = timer_us_gettime64();
	const off_t off = g_dcPlmVerify ? dcPlmTell(f) : 0;
	ssize_t r;
	if (!raInit()) {
		r = dcReadOnce(f, buf, n);
		if (r > 0) g_dcPlmReadBytes += (uint64_t)r;
		g_dcPlmReads++;
	} else {
		raAttach(f);
		size_t done = 0;
		ssize_t last = 0;
		while (done < n) {
			if (g_raPos < g_raLen) {
				size_t c = g_raLen - g_raPos;
				if (c > n - done) c = n - done;
				memcpy((uint8_t *)buf + done, g_raBuf + g_raPos, c);
				g_raPos += c;
				done += c;
				continue;
			}
			/* tampon courant epuise : prendre le tampon anticipe (le demander s'il ne l'est pas encore) */
			if (g_raState == 0) raRequest();
			if (g_raState == 1) g_dcPlmReadWaits++;
			sem_wait(&g_raDone); /* immediat si la lecture est deja finie (etat 2) */
			last = g_raNextLen;
			g_raBase += (off_t)g_raLen;
			g_raPos = g_raLen = 0;
			g_raState = 0;
			if (last <= 0) break;
			uint8_t *t = g_raBuf; g_raBuf = g_raNext; g_raNext = t;
			g_raLen = (size_t)last;
			g_dcPlmReadBytes += (uint64_t)last;
			if ((size_t)last == DC_RA) raRequest(); /* le suivant pendant qu'on consomme celui-ci */
		}
		r = done ? (ssize_t)done : last;
	}
	const uint64_t d = timer_us_gettime64() - a;
	g_dcPlmReadUs += d;
	if (d > g_dcPlmReadMaxUs) g_dcPlmReadMaxUs = d;
	if (g_dcPlmVerify && r > 0 && off >= 0) {
		unsigned b = ((unsigned)off + kFileVfyBlock - 1) / kFileVfyBlock;
		for (; b < kFileVfyCount && (b + 1) * kFileVfyBlock <= (unsigned)off + (unsigned)r; b++) {
			const uint32_t *w = (const uint32_t *)((const uint8_t *)buf + (b * kFileVfyBlock - (unsigned)off));
			uint32_t h = 2166136261u;
			if (((uintptr_t)w & 3) == 0) {
				for (unsigned i = 0; i < kFileVfyBlock / 4; i++) { h ^= w[i]; h *= 16777619u; }
			} else {
				const uint8_t *p = (const uint8_t *)w;
				for (unsigned i = 0; i < kFileVfyBlock; i += 4) {
					uint32_t v = (uint32_t)p[i] | ((uint32_t)p[i + 1] << 8) | ((uint32_t)p[i + 2] << 16) | ((uint32_t)p[i + 3] << 24);
					h ^= v; h *= 16777619u;
				}
			}
			g_dcPlmVfyBlocks++;
			if (h != kFileVfy[b]) {
				if (!g_dcPlmVfyBad) g_dcPlmVfyFirst = b * kFileVfyBlock;
				g_dcPlmVfyBad++;
			}
		}
	}
	return r;
}

/* Tampon de sortie (macroblocs dans l'ordre du convertisseur YUV) de la prochaine image decodee : sans copie, le
   decodeur ecrit directement dans l'anneau du lecteur. L'image rendue par plm_decode_video est la precedente (ordre
   d'affichage, sans images B) : son display pointe sur le tampon fourni a l'appel d'avant. */
void dcPlmSetTarget(plm_t *plm, uint32_t **rows) {
	if (!plm || !plm->video_decoder) return;
	plm->video_decoder->frame_current.display = rows[0];
	plm->video_decoder->frame_current.rows = rows;
}

/* Saut des images B (sans les decoder) tant que skip est vrai ; renvoie le nombre d'images sautees depuis le debut. */
unsigned dcPlmSetSkipB(plm_t *plm, int skip) {
	if (!plm || !plm->video_decoder) return 0;
	plm->video_decoder->dc_skip_b = skip;
	return plm->video_decoder->dc_skipped;
}

/* Fonctionnement d'origine (essai) : un tampon display propre a chacune des 3 images de pl_mpeg. */
void dcPlmSetOwnDisplays(plm_t *plm, uint32_t *a, uint32_t *b, uint32_t *c) {
	if (!plm || !plm->video_decoder) return;
	plm->video_decoder->frame_current.display = a;
	plm->video_decoder->frame_forward.display = b;
	plm->video_decoder->frame_backward.display = c;
	plm->video_decoder->frame_current.rows = plm->video_decoder->frame_forward.rows =
		plm->video_decoder->frame_backward.rows = NULL;
}

/* Diagnostic (images B fausses sur la console seulement, de facon non deterministe) : les plans des deux images de
   reference sont-ils modifies entre deux decodages (ou pendant le decodage d'une image B, qui ne les ecrit pas) ?
   Empreinte par tranche de 4 Ko (un mot sur 8). store = 1 : nouvelle reference ; store = 0 : comparaison. */
#define DC_SIG_CHUNK 4096
#define DC_SIG_MAX 160
typedef struct {
	const uint8_t *base;
	int n;
	uint32_t h[DC_SIG_MAX];
} dc_refsig;
static dc_refsig g_dcSig[2];

static void dcSigCompute(const uint8_t *base, size_t len, dc_refsig *s) {
	s->base = base;
	s->n = 0;
	for (size_t o = 0; o < len && s->n < DC_SIG_MAX; o += DC_SIG_CHUNK) {
		const uint32_t *w = (const uint32_t *)(base + o);
		size_t words = (len - o < DC_SIG_CHUNK ? len - o : DC_SIG_CHUNK) / 4;
		uint32_t h = 2166136261u;
		for (size_t i = 0; i < words; i += 8) { h ^= w[i]; h *= 16777619u; }
		s->h[s->n++] = h;
	}
}

int dcPlmRefCheck(plm_t *plm, int store, int *which, unsigned *offset) {
	if (!plm || !plm->video_decoder || !plm->video_decoder->has_sequence_header) return 0;
	plm_video_t *v = plm->video_decoder;
	// plan Y seul : les plans Cr / Cb sont alloues a part (04/12)
	const size_t len = (size_t)v->luma_width * v->luma_height;
	const plm_frame_t *f[2] = {&v->frame_forward, &v->frame_backward};
	int bad = 0;
	for (int k = 0; k < 2; k++) {
		const uint8_t *base = f[k]->y.data;
		if (store) {
			dcSigCompute(base, len, &g_dcSig[k]);
			continue;
		}
		const dc_refsig *s = g_dcSig[0].base == base ? &g_dcSig[0] : (g_dcSig[1].base == base ? &g_dcSig[1] : 0);
		if (!s) continue;
		dc_refsig now;
		dcSigCompute(base, len, &now);
		for (int i = 0; i < now.n && i < s->n; i++)
			if (now.h[i] != s->h[i]) {
				if (!bad && which) { *which = k; *offset = (unsigned)i * DC_SIG_CHUNK; }
				bad++;
			}
	}
	return bad;
}

int dcPlmLastWasB(plm_t *plm) {
	return plm && plm->video_decoder && plm->video_decoder->picture_type == PLM_VIDEO_PICTURE_TYPE_B;
}

/* Programme de test (dc/mpegtest) : alimentation du decodeur depuis la memoire, sans disque.
   dcPlmTestWrite : par plm_buffer_write (chemin « ajout », copie plm_sq_copy_bytes).
   dcPlmTestLoad : comme plm_buffer_load_file_callback / plm_buffer_ring_fs_read_into (chemin des fichiers), la
   lecture du disque etant remplacee par une copie : how 0 = memcpy (lecture par le processeur), how 1 = DMA simule
   (invalidation du cache de la destination puis ecriture par store queues, qui contournent le cache comme un DMA). */
static uint8_t *g_testBounce;
#define DC_TEST_BOUNCE 65536

static size_t dcTestCopy(dc_test_src *s, uint8_t *d, size_t n) {
	if (n > s->left) n = s->left;
	if (!n) return 0;
	if (s->how == 1 && !g_testBounce) g_testBounce = (uint8_t *)memalign(32, DC_TEST_BOUNCE);
	if (s->how != 1 || !g_testBounce) {
		memcpy(d, s->p, n);
	} else {
		size_t pre = (32 - ((uintptr_t)d & 31)) & 31;
		if (pre > n) pre = n;
		memcpy(d, s->p, pre);
		size_t done = pre;
		while (n - done >= 32) {
			size_t chunk = (n - done) & ~(size_t)31;
			if (chunk > DC_TEST_BOUNCE) chunk = DC_TEST_BOUNCE;
			memcpy(g_testBounce, s->p + done, chunk); /* source alignee sur 8 pour sq_fast_cpy */
			dcache_inval_range((uintptr_t)(d + done), chunk);
			sq_lock(d + done);
			sq_fast_cpy(SQ_MASK_DEST(d + done), g_testBounce, chunk >> 5);
			sq_unlock();
			done += chunk;
		}
		memcpy(d + done, s->p + done, n - done);
	}
	s->p += n;
	s->left -= n;
	return n;
}

void dcPlmTestLoad(plm_buffer_t *self, void *user) {
	dc_test_src *s = (dc_test_src *)user;
	if (self->discard_read_bytes)
		plm_buffer_discard_read_bytes(self);
	const size_t want = self->capacity - self->length;
	const size_t until = plm_buffer_bytes_until_wrap(self, self->write_byte_pos);
	const size_t a = want < until ? want : until;
	const size_t r1 = dcTestCopy(s, self->bytes + self->write_byte_pos, a);
	if (!r1) {
		self->has_ended = TRUE;
		return;
	}
	self->write_byte_pos += r1;
	if (self->write_byte_pos >= self->capacity)
		self->write_byte_pos -= self->capacity;
	self->length += r1;
	if (want > r1 && r1 == a) {
		const size_t r2 = dcTestCopy(s, self->bytes, want - r1);
		if (r2) {
			self->write_byte_pos = r2;
			self->length += r2;
			plm_buffer_ring_sync_guard(self);
		}
	}
}

void dcPlmTestWrite(plm_buffer_t *self, void *user) {
	dc_test_src *s = (dc_test_src *)user;
	size_t n = s->left < 65536 ? s->left : 65536;
	if (!n) {
		plm_buffer_signal_end(self);
		return;
	}
	plm_buffer_write(self, (uint8_t *)s->p, n);
	s->p += n;
	s->left -= n;
}
