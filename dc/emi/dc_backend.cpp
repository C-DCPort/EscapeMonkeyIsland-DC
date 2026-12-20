// Backend ScummVM minimal pour Dreamcast (KallistiOS) : base = backend "null" de ScummVM.
// Rendu : le moteur dessine directement avec GfxPVR (pas de GraphicsManager). Son : une voix materielle AICA par voie du
// mixeur ScummVM (dc_hwmix.cpp) ; EMI_SOFTMIX=1 : ancien mixage logiciel vers un flux AICA (snd_stream).
#define FORBIDDEN_SYMBOL_ALLOW_ALL
#include "common/scummsys.h"
#include "common/events.h"
#include "common/array.h"
#include "common/timer.h"
#include "backends/keymapper/hardware-input.h"
#include "common/fs.h"
#include "common/endian.h"
#include "common/stream.h"
#include "backends/modular-backend.h"
#include "backends/mutex/null/null-mutex.h"
#include "backends/saves/default/default-saves.h"
#include "backends/timer/default/default-timer.h"
#include "backends/events/default/default-events.h"
#include "backends/mixer/null/null-mixer.h"
#include "backends/mixer/mixer.h"
#include "audio/mixer_intern.h"
#include "audio/audiostream.h"
#include "backends/graphics/null/null-graphics.h"
#include "backends/fs/posix/posix-fs-factory.h"
#include "base/main.h"

#include <kos.h>
#include "dc_prof.h"
#include <math.h>
#include <string.h>
#include <dc/sound/stream.h>
#include "dc_console.h"
#include "dc_input.h"
#include "dc_hwmix.h"
#include <dc/sound/sound.h>
#include <dc/sound/sfxmgr.h>
#include <dc/spu.h>
#include <dc/g2bus.h>
Common::SaveFileManager *dcCreateVmuSaveManager();


// Minuteurs sans rattrapage. Le DefaultTimerManager de ScummVM relance un minuteur en retard autant de fois qu'il le faut
// pour rattraper (boucle "while nextFireTime < now"). Avec le minuteur video (10 ms) et un decodage de 50 ms, chaque
// passage relancait le decodage plusieurs fois, ce qui augmentait le retard : jusqu'a 48 images decodees (jamais
// affichees) dans une seule image du moteur. Ici : au plus un appel par minuteur et par passage, puis prochain
// declenchement a "maintenant + intervalle".
class DcTimerManager : public Common::TimerManager {
	struct Slot { TimerProc proc; uint32 intervalMs; void *refCon; uint64 next; bool live; bool catchUp; };
	Common::Array<Slot> _slots;
	bool _inCheck = false;
public:
	bool installTimerProc(TimerProc proc, int32 interval, void *refCon, const Common::String &id) override {
		// Exception : le minuteur du son d'EMI (20 Hz) fait avancer les fondus de musique d'un pas fixe par appel.
		// Sans rattrapage, une image lente (changement de plan, 400 ms) ne comptait qu'un pas : le fondu de 2 s entre
		// deux variantes de la musique durait bien plus, et les dialogues a nombreux plans superposaient les variantes.
		// Lui est rattrape (au plus 10 appels d'un coup).
		Slot sl = {proc, (uint32)(interval / 1000 > 0 ? interval / 1000 : 1), refCon, timer_ms_gettime64() + (uint32)(interval / 1000), true,
		           id == "emiSoundCallback"};
		_slots.push_back(sl);
		return true;
	}
	void removeTimerProc(TimerProc proc) override {
		for (uint i = 0; i < _slots.size(); i++)
			if (_slots[i].proc == proc) _slots[i].live = false; // retire apres le passage en cours
		if (!_inCheck) compact();
	}
	void check() {
		if (_inCheck) return;
		_inCheck = true;
		const uint64 now = timer_ms_gettime64();
		const uint n = _slots.size(); // les minuteurs ajoutes pendant le passage attendront le suivant
		for (uint i = 0; i < n; i++) {
			if (!_slots[i].live || now < _slots[i].next) continue;
			if (_slots[i].catchUp) {
				int k = 0;
				while (now >= _slots[i].next && k < 10 && _slots[i].live) {
					_slots[i].next += _slots[i].intervalMs;
					_slots[i].proc(_slots[i].refCon);
					k++;
				}
				if (now >= _slots[i].next)
					_slots[i].next = now + _slots[i].intervalMs;
				continue;
			}
			_slots[i].next = now + _slots[i].intervalMs;
			_slots[i].proc(_slots[i].refCon);
		}
		_inCheck = false;
		compact();
	}
private:
	void compact() {
		for (uint i = 0; i < _slots.size();)
			if (!_slots[i].live) _slots.remove_at(i); else i++;
	}
};

// Fil de fond (patch binkthread, video/bink_decoder.cpp) : decode les plans des images Bink pendant que le jeu attend
// (limiteur d'images, synchro de l'affichage : ~45 % du temps pendant les cinematiques d'apres le profil). Priorite
// juste sous le jeu : il ne prend que le temps libre, l'affichage des images deja decodees n'est jamais retarde.
// Une tache a la fois ; le jeu ne l'attend jamais en tournant (le fil, moins prioritaire, ne tournerait pas) :
// dcBgWait dort par pas de 1 ms.
static void (*volatile g_bgFn)(void *) = nullptr;
static void *volatile g_bgArg = nullptr;
static volatile int g_bgBusy = 0;
static int g_bgReady = -1; // -1 : pas encore cree, 0 : echec (decodage dans le fil du jeu), 1 : pret
static semaphore_t g_bgGo;
#ifdef EMI_HEAPTRACE
extern "C" void dc_heaptrace_sound(uint32_t gapUs);
#endif
static void *bgThread(void *) {
	for (;;) {
		sem_wait(&g_bgGo);
		if (g_bgFn) g_bgFn(g_bgArg);
		g_bgBusy = 0;
	}
	return nullptr;
}
bool dcBgStart(void (*fn)(void *), void *arg) {
	if (g_bgReady < 0) {
		sem_init(&g_bgGo, 0);
		kthread_attr_t a;
		memset(&a, 0, sizeof a);
		a.create_detached = true;
		a.stack_size = 32 * 1024;
		a.prio = PRIO_DEFAULT + 1; // sous le jeu, au-dessus du fil du journal (+2)
		a.label = "decodage";
		kthread_t *t = thd_create_ex(&a, &bgThread, nullptr);
		g_bgReady = t ? 1 : 0;
		if (t) dc_prof_bg(t, &g_bgBusy); // profil du fil (lignes PROFBG)
		fprintf(stderr, "VIDEO : fil de decodage %s\n", g_bgReady ? "cree" : "NON CREE (decodage dans le fil du jeu)");
	}
	if (g_bgReady != 1 || g_bgBusy)
		return false;
	g_bgFn = fn;
	g_bgArg = arg;
	g_bgBusy = 1;
	sem_signal(&g_bgGo);
	return true;
}
bool dcBgBusy() { return g_bgBusy != 0; }
void dcBgWait() {
	while (g_bgBusy)
		thd_sleep(1);
}

// Verrous reels : le mixeur tourne maintenant dans son propre fil (flux AICA), en parallele du moteur.
class KosMutexInternal : public Common::MutexInternal {
	mutex_t _m;
public:
	KosMutexInternal() { mutex_init(&_m, MUTEX_TYPE_RECURSIVE); }
	~KosMutexInternal() override { mutex_destroy(&_m); }
	bool lock() override { return mutex_lock(&_m) == 0; }
	bool unlock() override { return mutex_unlock(&_m) == 0; }
};

// Son : le mixeur de ScummVM remplit un flux stereo 16 bits de l'AICA (snd_stream de KOS). Un fil dedie, plus
// prioritaire que le moteur, appelle snd_stream_poll toutes les 10 ms : le son ne depend plus de la cadence du jeu.
// Tampon de 8 Ko par voie (~186 ms a 22 kHz) : assez pour les chargements, avance de l'horloge video limitee.
// Statistiques du son, ecrites par le fil audio, lues et remises a zero par le journal (fil du jeu)
// Test du son : bouton X tenu au demarrage. 4 s de la de reference (440 Hz + 2,5 kHz) ecrit directement a 44,1 kHz
// vers l'AICA, puis 4 s du meme son genere a 22 kHz et passe par le sur-echantillonnage. Si les deux sont propres, la
// chaine AICA (et l'emulateur) n'y est pour rien : le gresillement vient des sons du jeu ou du mixeur.
static uint64 g_sndTestStart = 0;
// Son du jeu en pause pendant une video MPEG qui a son propre son (dcAudioPause) : le flux du mixeur ne rend que du
// silence, sans mixage, limiteur ni filtre demi-bande (journal 014 : 5,6 % du processeur pour mixer du silence).
static volatile bool g_gameAudioPaused = false;
// Video MPEG jouee pendant que le jeu continue (dcGameAudioHold) : les sons en cours sont en pause, ceux que les
// scripts lancent pendant la video jouent ; tant qu'aucun effet ni voix n'existe, silence sans mixage.
static volatile bool g_gameAudioHold = false;
extern volatile uint32_t g_dcBeatSnd; // dc_console.cpp : chien de garde
static volatile bool g_gameAudioQuiet = false;
static int g_sndTestPhase = 0;
// Relance du jeu (dc_restart.cpp) : le fil du son se gare (plus d'acces a la puce son) avant l'arret du son de KOS
volatile int g_dcSndHalt = 0, g_dcSndParked = 0;
static void dcSndPark() {
	g_dcSndParked = 1;
	for (;;) { g_dcBeatSnd = g_dcBeatSnd + 1; thd_sleep(50); }
}
static volatile uint32 g_sndJumps = 0, g_sndLimit = 0;
// Origine des sauts : en debut de bloc (frontiere de mixCallback, ou le mixeur change les volumes sans rampe) et
// types de canaux actifs quand un bloc contient un saut (musique, effets, voix, autres)
static volatile uint32 g_sndJumpEdge = 0, g_sndJumpMus = 0, g_sndJumpSfx = 0, g_sndJumpSpk = 0, g_sndJumpOnly = 0;
// Attentes du moteur (rapport ATTENTE toutes les 3 s) : sommeils demandes (delayMillis), verrou du disque (stubs.cpp)
extern "C" { volatile uint32_t g_ioLockWaitMs = 0; }
static volatile uint32 g_sleepMs = 0, g_sleepCalls = 0;
static volatile uint32 g_sndCalls = 0, g_sndMaxGap = 0, g_sndMixUs = 0, g_sndClip = 0, g_sndLate = 0;

// Son des videos : son PS2 (PCM 48 kHz stereo) converti hors ligne en ADPCM 4 bits 44,1 kHz (tools/emi_pss.py dca,
// fichiers <video>.dca a cote des .m4b), decode ICI (quelques operations par echantillon) et joue en PCM 16 bits par
// un second flux KOS, hors mixeur (le lecteur, engines/grim/movie/bink.cpp, saute alors les paquets son du Bink).
// Pas de decodage ADPCM par la puce son : a chaque tour de son tampon circulaire, elle reprend l'etat de decodeur
// du debut du tampon, ce qui faisait des craquements et des coupures toutes les 0,7 s.
// Lancement / arret / pause demandes par le fil du jeu, executes par le fil son (seul a toucher aux flux KOS).
static mutex_t g_vaLock = MUTEX_INITIALIZER;
static Common::SeekableReadStream *g_vaNew = nullptr; // flux a lancer (pris par le fil son)
static volatile int g_vaReq = 0;                     // 1 : lancer g_vaNew, 2 : arreter
// ADPCM decode par la puce son elle-meme (flux KOS en mode ADPCM "long stream", 4 bits) : le .dca est envoye tel quel,
// plus aucun calcul sur le SH4 ; sinon decodage par le processeur et flux PCM 16 bits (comme avant).
static volatile bool g_vaHwNext = false;
static bool g_vaHw = false;
static volatile int g_vaVol = 255;
static volatile bool g_vaMute = false, g_vaMuteChg = false;
static Common::SeekableReadStream *g_vaStream = nullptr; // fil son seulement
static snd_stream_hnd_t g_vaHnd = SND_STREAM_INVALID;
static bool g_vaPlaying = false;
static uint32 g_vaLeft = 0, g_vaShort = 0;
enum { kVaBuf = 32768 }; // octets par voie dans la memoire son (16 384 echantillons 16 bits, 0,37 s a 44,1 kHz)
static uint32 g_vaCh = 2;
static int32 g_vaCur[2], g_vaStep[2];   // etat du decodeur ADPCM (comme la puce : tools/emi_adpcm.c)
// Horloge du son des videos (dcVideoAudioMs) : trames donnees a KOS (g_vaFed), instant du dernier remplissage
// (g_vaFedT, ms), trames donnees au premier remplissage (g_vaPre : avance de l'ecriture sur la lecture, constante
// ensuite puisque KOS ne redemande que ce que la puce a joue). Ecrites par le fil son, lues par le fil du jeu.
static volatile uint32 g_vaFed = 0, g_vaFedT = 0, g_vaRate = 44100;
static volatile int32 g_vaPre = -1;
static volatile int g_vaLastMs = 0; // derniere valeur rendue par dcVideoAudioMs (horloge croissante)

static void vaStartReq(Common::SeekableReadStream *s, int volume, bool hw) {
	mutex_lock(&g_vaLock);
	g_vaHwNext = hw;
	delete g_vaNew;
	g_vaNew = s;
	g_vaVol = volume < 0 ? 0 : volume > 255 ? 255 : volume;
	g_vaMute = false;
	g_vaReq = 1;
	mutex_unlock(&g_vaLock);
}

void dcVideoAudioStart(Common::SeekableReadStream *s, int volume) { vaStartReq(s, volume, false); }

void dcVideoAudioStop() {
	mutex_lock(&g_vaLock);
	delete g_vaNew;
	g_vaNew = nullptr;
	g_vaReq = 2;
	mutex_unlock(&g_vaLock);
}

// Pause : le flux continue en silence (le decodeur ADPCM de la puce ne peut pas reprendre au milieu d'un flux sans
// son etat) ; apres une pause en pleine video, le son est donc en avance sur l'image.
void dcVideoAudioPause(bool p) {
	g_vaMute = p;
	g_vaMuteChg = true;
}

// Decodeur rapide (meme resultat que vaDecode, verifie sur 2e8 quartets) : etat en registres, signe et
// multiplicateur dans une table, bornes sans saut. d = (pas * mul) / 8 tronque vers 0 comme l'original.
static const int32 kVaMulS[16] = {1, 3, 5, 7, 9, 11, 13, 15, -1, -3, -5, -7, -9, -11, -13, -15};
static const int32 kVaScale[16] = {0xe6, 0xe6, 0xe6, 0xe6, 0x133, 0x199, 0x200, 0x266, 0xe6, 0xe6, 0xe6, 0xe6, 0x133, 0x199, 0x200, 0x266};
static inline int16 vaStep(int32 &cur, int32 &st, int nib) {
	int32 d = st * kVaMulS[nib];
	d = d >= 0 ? d >> 3 : -((-d) >> 3);
	int32 v = cur + d;
	v = v > 32767 ? 32767 : v < -32768 ? -32768 : v;
	int32 s2 = (st * kVaScale[nib]) >> 8;
	st = s2 < 0x7f ? 0x7f : s2 > 0x6000 ? 0x6000 : s2;
	cur = v;
	return (int16)v;
}
// temps passe a decoder le son des videos (fil son), pour le journal
static uint64 g_vaCbUs = 0, g_vaCbT0 = 0;
static uint32 g_vaCbN = 0;

static inline int16 vaDecode(int c, int nib) {
	static const int32 mul[8] = {1, 3, 5, 7, 9, 11, 13, 15};
	static const int32 scale[8] = {0x0e6, 0x0e6, 0x0e6, 0x0e6, 0x133, 0x199, 0x200, 0x266};
	const int32 d = g_vaStep[c] * mul[nib & 7] / 8;
	int32 v = (nib & 8) ? g_vaCur[c] - d : g_vaCur[c] + d;
	if (v > 32767) v = 32767;
	if (v < -32768) v = -32768;
	int32 st = (g_vaStep[c] * scale[nib & 7]) >> 8;
	if (st < 0x7f) st = 0x7f;
	if (st > 0x6000) st = 0x6000;
	g_vaCur[c] = v;
	g_vaStep[c] = st;
	return (int16)v;
}

// KOS demande "bytes" octets de PCM 16 bits entrelace ; le fichier : un octet par trame stereo (gauche quartet haut,
// droite quartet bas), ou deux echantillons par octet en mono (quartet bas d'abord)
static void *vaCb(snd_stream_hnd_t, int bytes, int *got) {
	alignas(32) static int16 out[kVaBuf];       // kVaBuf * 2 octets : la demande maximale (tampon entier)
	alignas(4) static uint8 in[kVaBuf / 2];
	const uint64 cbT = timer_us_gettime64();
	if (g_vaHw) {
		// ADPCM tel quel : KOS demande "bytes" octets (les deux voies) et les separe lui-meme (snd_adpcm_split :
		// quartet haut a gauche, bas a droite, comme le .dca). Stereo : un octet par trame ; mono : deux.
		uint8 *o = (uint8 *)out;
		if (bytes > (int)sizeof out) bytes = sizeof out;
		int n = 0;
		if (g_vaStream && g_vaLeft) {
			uint32 want = (uint32)bytes;
			if (want > g_vaLeft) want = g_vaLeft;
			n = (int)g_vaStream->read(o, want);
			if ((uint32)n < want) { g_vaShort++; g_vaLeft = 0; }
			else g_vaLeft -= n;
			if (n < 0) n = 0;
		}
		// fin : quartets 0 / 8 alternes (+d, -d) : le pas retombe au minimum, la valeur ne bouge presque plus
		for (int i = n; i < bytes; i++) o[i] = g_vaCh == 2 ? ((i & 1) ? 0x88 : 0x00) : 0x80;
		*got = bytes;
		g_vaCbUs += timer_us_gettime64() - cbT;
		g_vaCbN++;
		g_vaFedT = (uint32)timer_ms_gettime64();
		g_vaFed += g_vaCh == 2 ? (uint32)bytes : 2u * (uint32)bytes;
		return out;
	}
	if (bytes > (int)sizeof out) bytes = sizeof out;
	const int frames = bytes / (2 * (int)g_vaCh);
	int nf = 0;
	if (g_vaStream && g_vaLeft) {
		uint32 want = g_vaCh == 2 ? (uint32)frames : (uint32)(frames + 1) / 2;
		if (want > g_vaLeft) want = g_vaLeft;
		const int n = (int)g_vaStream->read(in, want);
		if ((uint32)n < want) { g_vaShort++; g_vaLeft = 0; }
		else g_vaLeft -= n;
		if (g_vaCh == 2) {
			int32 c0 = g_vaCur[0], s0 = g_vaStep[0], c1 = g_vaCur[1], s1 = g_vaStep[1];
			const int m = n < frames ? n : frames;
			int16 *o = out;
			for (int i = 0; i < m; i++) {
				const int b = in[i];
				o[0] = vaStep(c0, s0, b >> 4);
				o[1] = vaStep(c1, s1, b & 15);
				o += 2;
			}
			nf = m;
			g_vaCur[0] = c0; g_vaStep[0] = s0; g_vaCur[1] = c1; g_vaStep[1] = s1;
		} else {
			for (int i = 0; i < n && nf < frames; i++) {
				out[nf++] = vaDecode(0, in[i] & 15);
				if (nf < frames) out[nf++] = vaDecode(0, in[i] >> 4);
			}
		}
	}
	// fin du son : silence, en ramenant doucement le dernier echantillon vers 0 (pas de claquement)
	for (; nf < frames; nf++)
		for (uint32 c = 0; c < g_vaCh; c++) {
			g_vaCur[c] -= g_vaCur[c] / 64;
			out[g_vaCh * nf + c] = (int16)g_vaCur[c];
		}
	*got = frames * 2 * (int)g_vaCh;
	g_vaCbUs += timer_us_gettime64() - cbT;
	g_vaCbN++;
	g_vaFedT = (uint32)timer_ms_gettime64();
	g_vaFed += frames;
	return out;
}

// Position du son de la video en cours, en ms depuis son debut (-1 : pas de son de video, ou pas encore parti).
// Sert d'horloge a l'image (patch audioclock) : la puce son joue a son rythme ; l'horloge systeme de la video
// derivait par rapport a elle (sous-titres et images en avance sur les voix par moments, journal du 23/11).
int dcVideoAudioMs() {
	if (g_vaReq || !g_vaPlaying || g_vaPre < 0)
		return -1;
	uint32 fed, t;
	do {
		fed = g_vaFed;
		t = g_vaFedT;
	} while (fed != g_vaFed);
	const int32 pre = g_vaPre;
	if ((int32)fed < pre)
		return -1;
	// la puce a continue depuis le dernier remplissage. En ADPCM, KOS ne remplit que par demi-anneau (0,74 s) :
	// l'ancienne borne de 500 ms figeait l'horloge 0,24 s a chaque tour puis la faisait sauter (journal 014 : images
	// "en retard" de 241 ms au plus avec la reserve pleine, saccades). Borne : un anneau entier.
	uint32 since = (uint32)timer_ms_gettime64() - t;
	if (since > 1600)
		since = 1600;
	int ms = (int)((uint64)(fed - (uint32)pre) * 1000u / g_vaRate) + (int)since;
	// KOS arrondit chaque demande a 2048 echantillons : au remplissage l'horloge peut reculer de ~46 ms ; on la
	// garde croissante (plusieurs fils la lisent : au pire une lecture voit l'ancienne valeur)
	const int last = g_vaLastMs;
	if (ms < last) ms = last;
	else g_vaLastMs = ms;
	return ms;
}

// Son des cinematiques MPEG (dc_mpeg.cpp, hors ScummVM) : meme flux que le son des videos Bink, lu directement par
// le systeme de fichiers de KOS. Lu par le fil son (16 Ko par remplissage, ~0,37 s d'avance).
namespace {
class DcKosReadStream : public Common::SeekableReadStream {
public:
	explicit DcKosReadStream(file_t f) : _f(f), _size((int64)fs_total(f)), _eos(false) {}
	~DcKosReadStream() override { fs_close(_f); }
	uint32 read(void *p, uint32 n) override {
		const ssize_t r = fs_read(_f, p, n);
		if (r <= 0) { _eos = true; return 0; }
		if ((uint32)r < n) _eos = true;
		return (uint32)r;
	}
	bool eos() const override { return _eos; }
	int64 pos() const override { return (int64)fs_tell(_f); }
	int64 size() const override { return _size; }
	bool seek(int64 off, int whence = SEEK_SET) override {
		_eos = false;
		return fs_seek(_f, (off_t)off, whence) >= 0;
	}
private:
	file_t _f;
	int64 _size;
	bool _eos;
};
} // namespace

// Lance <path> (.dca, en-tete DCVA) ; rend sa duree en ms, -1 si absent ou invalide (video sans son).
int dcVideoAudioStartFile(const char *path, int volume, bool hw) {
	file_t f = fs_open(path, O_RDONLY);
	if (f == FILEHND_INVALID) return -1;
	uint8 h[32];
	if (fs_read(f, h, 32) != 32 || memcmp(h, "DCVA", 4) || READ_LE_UINT32(h + 4) != 1 || !READ_LE_UINT32(h + 8)) {
		fs_close(f);
		return -1;
	}
	const uint32 rate = READ_LE_UINT32(h + 8), frames = READ_LE_UINT32(h + 16);
	fs_seek(f, 0, SEEK_SET); // vaService relit l'en-tete
	vaStartReq(new DcKosReadStream(f), volume, hw);
	return (int)((uint64)frames * 1000u / rate);
}

static void vaService() {
	if (g_vaReq) {
		mutex_lock(&g_vaLock);
		const int req = g_vaReq;
		const bool hwReq = g_vaHwNext;
		Common::SeekableReadStream *s = g_vaNew;
		g_vaNew = nullptr;
		g_vaReq = 0;
		mutex_unlock(&g_vaLock);
		if (g_vaPlaying) {
			snd_stream_stop(g_vaHnd);
			g_vaPlaying = false;
			const uint64 el = timer_us_gettime64() - g_vaCbT0;
			fprintf(stderr, "SON video : arret (%u octets non lus, %u lectures courtes) ; lecture%s %u ms en %u appels "
				"(%.1f %% du processeur)\n", (unsigned)g_vaLeft, (unsigned)g_vaShort, g_vaHw ? "" : " + decodage",
				(unsigned)(g_vaCbUs / 1000), (unsigned)g_vaCbN,
				el ? 100.0 * (double)g_vaCbUs / (double)el : 0.0);
		}
		delete g_vaStream;
		g_vaStream = nullptr;
		if (req == 1 && s) {
			uint8 h[32];
			const bool ok = s->read(h, 32) == 32 && !memcmp(h, "DCVA", 4) && READ_LE_UINT32(h + 4) == 1;
			const uint32 rate = READ_LE_UINT32(h + 8), ch = READ_LE_UINT32(h + 12), frames = READ_LE_UINT32(h + 16);
			if (!ok || (ch != 1 && ch != 2) || rate < 8000 || rate > 48000) {
				fputs("SON video : fichier .dca invalide, video sans son\n", stderr);
				delete s;
				return;
			}
			if (g_vaHnd == SND_STREAM_INVALID) g_vaHnd = snd_stream_alloc(&vaCb, kVaBuf);
			if (g_vaHnd == SND_STREAM_INVALID) {
				fputs("SON video : pas de second flux AICA, video sans son\n", stderr);
				delete s;
				return;
			}
			g_vaStream = s;
			g_vaLeft = ch == 2 ? frames : (frames + 1) / 2;
			g_vaShort = 0;
			g_vaCh = ch;
			g_vaCur[0] = g_vaCur[1] = 0;
			g_vaStep[0] = g_vaStep[1] = 0x7f;
			g_vaRate = rate;
			g_vaFed = 0;
			g_vaPre = -1;
			g_vaCbUs = 0;
			g_vaCbN = 0;
			g_vaCbT0 = timer_us_gettime64();
			g_vaHw = hwReq;
			snd_stream_volume(g_vaHnd, g_vaVol);
			if (g_vaHw) snd_stream_start_adpcm(g_vaHnd, rate, ch == 2);
			else snd_stream_start(g_vaHnd, rate, ch == 2);
			// avance de l'ecriture sur la lecture = tout le remplissage initial de KOS (deux moities de l'anneau), pas
			// seulement le premier appel : sinon l'horloge du son avancait d'une demi-anneau (0,74 s en ADPCM, journal
			// 012 : "horloge systeme - son : -691 ms", images "en retard" et images B sautees ; ~0,18 s en PCM)
			g_vaFedT = (uint32)timer_ms_gettime64();
			g_vaLastMs = 0;
			g_vaPre = (int32)g_vaFed;
			snd_stream_volume(g_vaHnd, g_vaVol);
			g_vaPlaying = true;
			g_vaMuteChg = false;
			fprintf(stderr, "SON video : ADPCM decode par %s, %u Hz, %u voie(s), %.1f s, volume %d\n",
				g_vaHw ? "la puce son (flux ADPCM long)" : "le processeur", (unsigned)rate, (unsigned)ch, (double)frames / rate, (int)g_vaVol);
		} else {
			delete s;
		}
	}
	if (g_vaMuteChg) {
		g_vaMuteChg = false;
		if (g_vaPlaying) snd_stream_volume(g_vaHnd, g_vaMute ? 0 : g_vaVol);
	}
}

void dcTestTone(Audio::Mixer *mx);
// EMI_NOMUSIC=1 : la musique n'est jamais lancee (EMISound::setMusicState, patch camtime) : comparaison des a-coups
// et craquements aux changements de plan avec / sans musique.
#ifdef EMI_NOMUSIC
bool g_emiNoMusic = true;
#else
bool g_emiNoMusic = false;
#endif
// Memoire son (ARAM, 2 Mo, ~0,5 Mo pris au pire par les anneaux des voix) pretee au moteur pour des donnees froides
// lues rarement (textes de script.tab, patch locaram) : emiAramAlloc rend 0 si le son n'est pas pret ou si l'ARAM est
// pleine (l'appelant garde alors ses donnees en RAM). Longueurs arrondies au mot de 4 octets par KOS.
// Reperes de blocage a l'ecran (dc_console.cpp, actifs si /sd/emi_reperes.txt existe)
extern "C" volatile int g_dcCrumbOn;
extern "C" void dc_crumb_draw(int slot, int code);
extern "C" int dc_crumb_main();
#define DC_CRUMB(s, c) do { if (g_dcCrumbOn) dc_crumb_draw((s), (c)); } while (0)
static bool g_emiAramOk = false;
uint32 emiAramAlloc(uint32 bytes) { return g_emiAramOk ? (uint32)snd_mem_malloc((bytes + 31) & ~31u) : 0; }
void emiAramWrite(uint32 dst, const void *src, uint32 bytes) {
	const int sl = dc_crumb_main() ? 2 : 3;
	DC_CRUMB(sl, 6); spu_memload(dst, (void *)src, bytes); DC_CRUMB(sl, 0);
}
void emiAramRead(uint32 src, void *dst, uint32 bytes) {
	const int sl = dc_crumb_main() ? 2 : 3;
	DC_CRUMB(sl, 6); spu_memread(dst, src, bytes); DC_CRUMB(sl, 0);
}
void emiAramFree(uint32 a) { if (a) snd_mem_free(a); }
// Plus grand bloc libre de l'ARAM (journal). snd_mem_available de KOS compte aussi les blocs pris : essais reels
// (prise puis rendu), recherche par dichotomie au Ko pres.
// 03/12 soir : plus grand bloc libre donne par KOS (snd_mem_available) ; la recherche par essais d'avant faisait
// ecrire a KOS "snd_mem_malloc: no chunks big enough" a chaque essai rate (log 027 : 20 lignes par morceau de partie)
// 03/12 nuit : retour aux essais. Console figee pendant une sauvegarde juste apres le passage a snd_mem_available
// (verrou de KOS pris depuis le fil du jeu pendant que le fil son tourne) : la sauvegarde ne s'en sert plus du tout
// (VmuOut verifie la marge par une seule prise d'essai), il ne reste que le journal du demarrage.
uint32 emiAramAvail() {
	if (!g_emiAramOk) return 0;
	uint32 lo = 0, hi = 2u << 20;
	while (hi - lo > 1024) {
		const uint32 mid = (lo + hi) / 2 & ~31u;
		const uint32 a = (uint32)snd_mem_malloc(mid);
		if (a) { snd_mem_free(a); lo = mid; } else hi = mid;
	}
	return lo;
}
// patch invkeep (03/12) : VRAM libre pour DcMemFree (dc_menu.lua, objets de l'inventaire gardes)
size_t emiVramFreeBytes() { return pvr_mem_available(); }
size_t emiHeapFreeBytes(); // stubs.cpp
// lua_v2.cpp (patch invkeep) les declare dans namespace Grim : memes fonctions sous ce nom
namespace Grim {
size_t emiHeapFreeBytes() { return ::emiHeapFreeBytes(); }
size_t emiVramFreeBytes() { return ::emiVramFreeBytes(); }
}
// localize.cpp (patch locaram) les declare dans namespace Grim : memes fonctions sous ce nom
namespace Grim {
uint32 emiAramAlloc(uint32 bytes) { return ::emiAramAlloc(bytes); }
void emiAramWrite(uint32 dst, const void *src, uint32 bytes) { ::emiAramWrite(dst, src, bytes); }
void emiAramRead(uint32 src, void *dst, uint32 bytes) { ::emiAramRead(src, dst, bytes); }
void emiAramFree(uint32 a) { ::emiAramFree(a); }
uint32 emiAramAvail() { return ::emiAramAvail(); }
}
#ifndef EMI_SOFTMIX
// Voix materielles : commandes au pilote ARM de KOS (memes structures que dc/sound/aica_comm.h, recopiees pour ne pas
// dependre des types uint32 de ce fichier).
namespace {
struct EmiAicaCmd { uint32_t size, cmd, timestamp, cmd_id, misc[4]; };
struct EmiAicaChan { uint32_t cmd, base, type, length, loop, loopstart, loopend, freq, vol, pan, pos, pad[5]; };
enum : uint32_t {
	kCmdChan = 2, kChStart = 1, kChStop = 2, kChUpdate = 3, kStartDelay = 0x00100000, kStartSync = 0x00200000,
	kSetFreq = 0x1000, kSetVol = 0x2000, kSetPan = 0x4000, kPcm16 = 0,
	kChannels = 0x20000 // AICA_MEM_CHANNELS : etat des 64 voix tenu par le pilote ARM (position comprise)
};
static_assert(sizeof(EmiAicaCmd) == 32 && sizeof(EmiAicaChan) == 64, "structures AICA");

struct KosHal : HwHal {
	struct Pkt { EmiAicaCmd c; EmiAicaChan ch; };
	static void send(Pkt &p, int chn) {
		p.c.cmd = kCmdChan;
		p.c.timestamp = 0;
		p.c.size = sizeof(Pkt) / 4;
		p.c.cmd_id = (uint32_t)chn;
		snd_sh4_to_aica(&p, p.c.size);
	}
	int chnAlloc() override { return snd_sfx_chn_alloc(); }
	void chnFree(int c) override { snd_sfx_chn_free(c); }
	uint32 memAlloc(uint32 bytes) override { return (uint32)snd_mem_malloc(bytes); }
	void memFree(uint32 a) override { snd_mem_free(a); }
	// spu_memload (mot par mot). Les store queues (spu_memload_sq) bloquaient le jeu a l'ouverture du menu des
	// options (fil son et fil du jeu en concurrence sur les store queues, utilisees aussi par le rendu) : abandonnees.
	void memLoad(uint32 dst, const void *src, uint32 bytes) override {
		const int sl = dc_crumb_main() ? 2 : 3;
		DC_CRUMB(sl, 6); spu_memload(dst, (void *)src, bytes); DC_CRUMB(sl, 0);
	}
	void memRead(uint32 src, void *dst, uint32 bytes) override {
		const int sl = dc_crumb_main() ? 2 : 3;
		DC_CRUMB(sl, 6); spu_memread(dst, src, bytes); DC_CRUMB(sl, 0);
	}
	void start(int n, const int *ch, const uint32 *base, uint32 len, int freq, const int *vol, const int *pan) override {
		// stereo : les deux voix preparees puis lancees au meme instant (bitmap : voix 0..31 seulement)
		const bool sync = n == 2 && ch[0] < 32 && ch[1] < 32;
		Pkt p;
		memset(&p, 0, sizeof p);
		snd_sh4_to_aica_stop();
		for (int k = 0; k < n; k++) {
			p.ch.cmd = kChStart | (sync ? kStartDelay : 0);
			p.ch.base = base[k];
			p.ch.type = kPcm16;
			p.ch.length = len;
			p.ch.loop = 1;
			p.ch.loopstart = 0;
			p.ch.loopend = len;
			p.ch.freq = (uint32_t)freq;
			p.ch.vol = (uint32_t)vol[k];
			p.ch.pan = (uint32_t)pan[k];
			send(p, ch[k]);
		}
		if (sync) {
			p.ch.cmd = kChStart | kStartSync;
			send(p, (1 << ch[0]) | (1 << ch[1]));
		}
		snd_sh4_to_aica_start();
	}
	void stop(int c) override { Pkt p; memset(&p, 0, sizeof p); p.ch.cmd = kChStop; send(p, c); }
	void setVol(int c, int v) override { Pkt p; memset(&p, 0, sizeof p); p.ch.cmd = kChUpdate | kSetVol; p.ch.vol = (uint32_t)v; send(p, c); }
	void setPan(int c, int v) override { Pkt p; memset(&p, 0, sizeof p); p.ch.cmd = kChUpdate | kSetPan; p.ch.pan = (uint32_t)v; send(p, c); }
	void setFreq(int c, int f) override { Pkt p; memset(&p, 0, sizeof p); p.ch.cmd = kChUpdate | kSetFreq; p.ch.freq = (uint32_t)f; send(p, c); }
	uint32 pos(int c) override {
		return (uint32)g2_read_32(0xa0800000u + kChannels + (uint32_t)c * sizeof(EmiAicaChan) + offsetof(EmiAicaChan, pos)) & 0xffff;
	}
	uint64 nowUs() override { return timer_us_gettime64(); }
};
} // namespace

// Son du jeu : chaque voie du mixeur ScummVM est jouee par sa propre voix AICA (dc_hwmix.cpp) : plus de mixage, de
// sur-echantillonnage ni de limiteur sur le SH4 ; l'AICA additionne, reechantillonne et regle volumes et
// panoramiques. Le fil son (plus prioritaire que le jeu) remplit les anneaux de chaque voix toutes les ~3 ms et
// s'occupe aussi du flux KOS du son des videos.
class DcMixerManager : public MixerManager {
public:
	enum { kMixRate = 22050 };
	bool _ok = false;
	HwMixer *_hw = nullptr;
	void init() override {
		Audio::g_emiHwMix = true; // avant toute voie : volumes entiers, pas de demi-bande
		_mixer = new Audio::MixerImpl(kMixRate, true, 1024);
		_mixer->setReady(true);
		if (snd_stream_init() < 0) {
			fputs("SON : snd_stream_init a echoue (son coupe)\n", stderr);
			Audio::g_emiHwMix = false;
			return;
		}
		_hw = new HwMixer(_mixer, new KosHal());
		_ok = true;
		g_emiAramOk = true;
#ifdef EMI_TONE
		dcTestTone(_mixer); // EMI_TONE=1 : son d'essai des le demarrage (sans bouton)
#endif
		kthread_attr_t attr;
		memset(&attr, 0, sizeof attr);
		attr.create_detached = true;
		attr.stack_size = 64 * 1024; // decodage des flux (MP3, VIMA) dans ce fil
		attr.prio = PRIO_DEFAULT - 2;
		attr.label = "son";
		kthread_t *t = thd_create_ex(&attr, &DcMixerManager::pump, this);
		if (!t) fputs("SON : fil audio non cree\n", stderr);
		fprintf(stderr, "SON : voix materielles AICA, anneaux de %d / %d trames (0,74 s), marge de volume %d/256\n",
			(int)HwMixer::kRing, (int)HwMixer::kRingBig, 192);
	}
	void suspendAudio() override { _audioSuspended = true; }
	int resumeAudio() override {
		if (!_audioSuspended) return -2;
		_audioSuspended = false;
		return 0;
	}
private:
	static void *pump(void *p) {
		DcMixerManager *m = (DcMixerManager *)p;
		uint64 last = 0;
		for (;;) {
			if (g_dcSndHalt) dcSndPark();
			g_dcBeatSnd = g_dcBeatSnd + 1; // chien de garde (dc_console.cpp)
			vaService();
			const uint64 t = timer_us_gettime64();
			if (last) {
				const uint32 gap = (uint32)((t - last) / 1000);
				if (gap > g_sndMaxGap) g_sndMaxGap = gap;
#ifdef EMI_HEAPTRACE
				if (gap >= 20) dc_heaptrace_sound((uint32_t)(t - last)); // tour du fil son en retard (dc_heap.cpp)
#endif
			}
			last = t;
			if (g_vaPlaying) snd_stream_poll(g_vaHnd); // son de la video d'abord : jamais retenu par le verrou du mixeur
			DC_CRUMB(7, 9);
			m->_hw->tick();
			DC_CRUMB(7, 0);
			g_sndCalls++;
			// 6 ms (au lieu de 3) : deux fois moins de lectures de position et de petites ecritures sur le bus G2 ;
			// les anneaux de 0,74 s laissent toute la marge
			thd_sleep(g_vaPlaying ? 3 : 6);
		}
		return nullptr;
	}
};
#else
// Sortie AICA a 44,1 kHz : le mixeur ScummVM travaille a 22,05 kHz (frequence des sons du jeu, pas de conversion) et
// chaque bloc est sur-echantillonne x2 par un filtre demi-bande (12 coefficients, plat jusqu'a ~8 kHz, images
// au-dessus de 14 kHz a -40 dB et plus). Sans cela, l'AICA interpole lineairement le 22 kHz : aigus metalliques.
class DcMixerManager : public MixerManager {
public:
	enum { kMixRate = 22050, kOutRate = 44100, kBufBytes = 24576, kTaps = 12, kHist = kTaps - 1, kLimit = 30000 };
	bool _ok = false;
	void init() override {
		_mixer = new Audio::MixerImpl(kMixRate, true, 1024);
		_mixer->setReady(true);
		if (snd_stream_init() < 0) { fputs("SON : snd_stream_init a echoue (son coupe)\n", stderr); return; }
		g_emiAramOk = true;
		_hnd = snd_stream_alloc(&DcMixerManager::cb, kBufBytes);
		if (_hnd == SND_STREAM_INVALID) { fputs("SON : pas de flux AICA (son coupe)\n", stderr); return; }
		g_self = this;
		snd_stream_volume(_hnd, 255);
		snd_stream_start(_hnd, kOutRate, 1);
		_ok = true;
#ifdef EMI_TONE
		dcTestTone(_mixer); // meme son d'essai avec l'ancien mixage (comparaison EMI_SOFTMIX=1)
#endif
		// pile de 64 Ko (32 par defaut) : le decodage MP3 de la musique (minimp3) prend ~17 Ko de pile dans le mixeur
		kthread_attr_t attr;
		memset(&attr, 0, sizeof attr);
		attr.create_detached = true;
		attr.stack_size = 64 * 1024;
		attr.prio = PRIO_DEFAULT - 2;
		attr.label = "son";
		kthread_t *t = thd_create_ex(&attr, &DcMixerManager::pump, this);
		if (!t) fputs("SON : fil audio non cree\n", stderr);
		fprintf(stderr, "SON : mixeur %d Hz, sortie AICA %d Hz stereo (x2 demi-bande), tampon %d Ko par voie (%d ms)\n",
			(int)kMixRate, (int)kOutRate, (int)(kBufBytes / 1024), (int)(kBufBytes / 2 * 1000 / kOutRate));
	}
	void suspendAudio() override { _audioSuspended = true; }
	int resumeAudio() override {
		if (!_audioSuspended) return -2;
		_audioSuspended = false;
		return 0;
	}
private:
	snd_stream_hnd_t _hnd = SND_STREAM_INVALID;
	static DcMixerManager *g_self;
	static void *pump(void *p) {
		DcMixerManager *m = (DcMixerManager *)p;
		for (;;) {
			if (g_dcSndHalt) dcSndPark();
			g_dcBeatSnd = g_dcBeatSnd + 1; // chien de garde (dc_console.cpp)
			vaService();
			if (g_vaPlaying) snd_stream_poll(g_vaHnd); // son de la video d'abord : jamais retenu par le mixeur du jeu
			snd_stream_poll(m->_hnd);
			thd_sleep(8);
		}
		return nullptr;
	}
	// KOS demande "bytes" octets entrelaces (gauche/droite) a 44,1 kHz, renvoie un tampon aligne sur 32 octets.
	static void *cb(snd_stream_hnd_t, int bytes, int *got) {
		static const int32 h[kTaps] = { -86, 379, -1079, 2543, -5848, 20475, 20475, -5848, 2543, -1079, 379, -86 };
		// KOS demande au plus la moitie du tampon par voie : kBufBytes / 4 trames stereo a 44 kHz, la moitie a 22 kHz
		alignas(32) static int16 out[kBufBytes / 2];
		alignas(32) static int16 in[(kHist + kBufBytes / 8) * 2]; // historique + trames a 22 kHz
		static bool primed = false;
		static uint64 lastUs = 0;
		const uint64 t0 = timer_us_gettime64();
		if (lastUs) {
			const uint32 gap = (uint32)((t0 - lastUs) / 1000);
			if (gap > g_sndMaxGap) g_sndMaxGap = gap;
			// trou plus long que le tampon AICA entier (278 ms) : il a tourne en boucle sur d'anciennes donnees
			if (gap > (uint32)(kBufBytes / 2 * 1000 / kOutRate)) g_sndLate++;
		}
		lastUs = t0;
		int frames = bytes / 8 * 2;                           // trames de sortie, paires
		if (frames > kBufBytes / 4) frames = kBufBytes / 4;
		const int nIn = frames / 2;
		// (g_gameAudioQuiet : calcule par le fil du jeu, dcGameAudioTick ; le fil son ne prend pas le verrou du mixeur)
		const bool quiet = g_gameAudioPaused || (g_gameAudioHold && g_gameAudioQuiet);
		if (quiet && !g_sndTestStart) {
			memset(out, 0, frames * 4);
			g_sndCalls++;
			*got = frames * 4;
			return out;
		}
		DcMixerManager *m = g_self;
		if (!primed) { memset(in, 0, sizeof in); primed = true; }
		int16 *src = in + kHist * 2;
		if (g_sndTestStart) {
			// oscillateurs entiers sur une table de sinus (pas de sin() double dans le fil audio)
			static int16 tab[1024];
			static bool tabOk = false;
			static uint32 ph1 = 0, ph2 = 0;
			if (!tabOk) { for (int i = 0; i < 1024; i++) tab[i] = (int16)(32767 * sin(2 * M_PI * i / 1024)); tabOk = true; }
			const uint64 el = timer_ms_gettime64() - g_sndTestStart;
			const int phase = el < 4000 ? 1 : el < 8000 ? 2 : 0;
			g_sndTestPhase = phase;
			const uint32 rate = phase == 1 ? (uint32)kOutRate : (uint32)kMixRate;
			const uint32 inc1 = (uint32)(440.0 * 4294967296.0 / rate), inc2 = (uint32)(2500.0 * 4294967296.0 / rate);
			if (phase == 1) {
				for (int i = 0; i < frames; i++) {
					const int16 v = (int16)((tab[ph1 >> 22] * 9 + tab[ph2 >> 22] * 4) / 33);
					ph1 += inc1; ph2 += inc2;
					out[2 * i] = out[2 * i + 1] = v;
				}
				lastUs = t0; g_sndCalls++;
				*got = frames * 4;
				return out;
			}
			if (phase == 2) {
				for (int i = 0; i < nIn; i++) {
					const int16 v = (int16)((tab[ph1 >> 22] * 9 + tab[ph2 >> 22] * 4) / 33);
					ph1 += inc1; ph2 += inc2;
					src[2 * i] = src[2 * i + 1] = v;
				}
			} else {
				g_sndTestStart = 0;
			}
		}
		if (g_sndTestStart) {
			// phase 2 : la remplie ci-dessus
		} else if (!m || !m->_mixer || m->_audioSuspended)
			memset(src, 0, nIn * 4);
		else {
			m->_mixer->mixCallback((byte *)src, nIn * 4);
			// Le mixeur travaille a mi-niveau (patch scummvm-emi-limiter) : gain x2 ici, avec un limiteur a anticipation.
			// Gain requis par trame (kLimit / crete), minimum sur les kN dernieres trames (file monotone : O(1) par
			// trame), moyenne glissante sur kN trames, son retarde de kN-1 trames : le gain descend en rampe AVANT la
			// crete (jamais d'ecretage), retour en ~60 ms. kN = 128 (5,8 ms) au lieu de 32 (1,4 ms) : une rampe de
			// 1,4 ms modulait les basses (musique + vagues + voix au port) et s'entendait comme un gresillement.
			enum { kN = 128, kD = kN - 1 };
			static int32 mr[kN], dl[kD][2], dqv[kN];
			static uint32 dqi[kN];
			static int32 sumM = -1, g = 32768;
			static int rp = 0, dp = 0, dqh = 0, dqn = 0;
			static uint32 tq = 0;
			if (sumM < 0) {
				for (int k = 0; k < kN; k++) mr[k] = 32768;
				memset(dl, 0, sizeof dl);
				sumM = 32768 * kN;
			}
			uint32 lim = 0;
			for (int i = 0; i < nIn; i++) {
				const int32 l = (int32)src[2 * i] * 2, r = (int32)src[2 * i + 1] * 2;
				int32 pk = l < 0 ? -l : l;
				const int32 pr = r < 0 ? -r : r;
				if (pr > pk) pk = pr;
				const int32 need = pk > kLimit ? (int32)(((int64)kLimit << 15) / pk) : 32768;
				// file monotone (valeurs croissantes de l'avant vers l'arriere) : avant = minimum de la fenetre
				while (dqn > 0 && dqv[(dqh + dqn - 1) & (kN - 1)] >= need) dqn--;
				dqv[(dqh + dqn) & (kN - 1)] = need;
				dqi[(dqh + dqn) & (kN - 1)] = tq;
				dqn++;
				while (tq - dqi[dqh] >= (uint32)kN) { dqh = (dqh + 1) & (kN - 1); dqn--; }
				tq++;
				const int32 m = dqv[dqh];
				sumM += m - mr[rp];
				mr[rp] = m;
				rp = (rp + 1) & (kN - 1);
				const int32 sm = sumM / kN; // <= gain requis par chacune des kN-1 trames qui sortent ensuite
				if (sm < g) g = sm;
				else if (g < sm) { g += ((sm - g) >> 10) + 1; if (g > sm) g = sm; }
				int32 ol = dl[dp][0], orr = dl[dp][1];
				dl[dp][0] = l; dl[dp][1] = r;
				dp = dp + 1 == kD ? 0 : dp + 1;
				if (g < 32768) {
					lim++;
					ol = (ol * g) >> 15;
					orr = (orr * g) >> 15;
				}
				src[2 * i] = (int16)(ol > 32767 ? 32767 : ol < -32768 ? -32768 : ol);
				src[2 * i + 1] = (int16)(orr > 32767 ? 32767 : orr < -32768 ? -32768 : orr);
			}
			g_sndLimit += lim;
		}
		{
			// sauts brusques dans le son mixe (voie gauche), meme critere que tools/emi_wvc : derivee seconde > 3000 et
			// > 12 fois sa moyenne glissante. Les voisins viennent de l'historique (in), donc pas de trou entre deux blocs.
			static int32 mean = 0; // moyenne x16
			static int32 hold = 0;
			uint32 j = 0;
			for (int n = 0; n < nIn; n++) {
				const int16 *x = in + (n + kHist - 1) * 2;     // trame courante = derniere trame connue - 1
				int32 d = (int32)x[-2] - 2 * (int32)x[0] + (int32)x[2];
				if (d < 0) d = -d;
				if (hold > 0) hold--;
				else if (d > 3000 && d > 12 * (mean >> 4)) { j++; hold = 32; if (n < 8) g_sndJumpEdge++; }
				mean += (16 * d - mean) >> 9;              // moyenne glissante sur ~512 trames, en 1/16
			}
			g_sndJumps += j;
			if (j && m && m->_mixer && !g_sndTestStart) {
				const bool mu = m->_mixer->hasActiveChannelOfType(Audio::Mixer::kMusicSoundType);
				const bool sf = m->_mixer->hasActiveChannelOfType(Audio::Mixer::kSFXSoundType);
				const bool sp = m->_mixer->hasActiveChannelOfType(Audio::Mixer::kSpeechSoundType);
				if (mu) g_sndJumpMus += j;
				if (sf) g_sndJumpSfx += j;
				if (sp) g_sndJumpSpk += j;
				if (mu && !sf && !sp) g_sndJumpOnly += j; // musique seule
			}
		}
		uint32 clip = 0;
		int16 *o = out;
		for (int n = 0; n < nIn; n++) {
			const int16 *x = in + n * 2;                      // x[0..kTaps-1] : fenetre de l'echantillon impair
			int32 l = 0, r = 0;
			for (int k = 0; k < kTaps; k++) { l += h[k] * x[k * 2]; r += h[k] * x[k * 2 + 1]; }
			l = (l + 16384) >> 15; r = (r + 16384) >> 15;
			if (l > 32767) l = 32767; else if (l < -32768) l = -32768;
			if (r > 32767) r = 32767; else if (r < -32768) r = -32768;
			const int16 cl = x[(kTaps / 2 - 1) * 2], cr = x[(kTaps / 2 - 1) * 2 + 1];
			if (cl == 32767 || cl == -32768 || cr == 32767 || cr == -32768) clip++;
			o[0] = cl; o[1] = cr; o[2] = (int16)l; o[3] = (int16)r;
			o += 4;
		}
		memmove(in, in + nIn * 2, kHist * 4);                // garde les kHist dernieres trames pour le bloc suivant
		g_sndClip += clip;
		g_sndCalls++;
		g_sndMixUs += (uint32)(timer_us_gettime64() - t0);
		*got = frames * 4;
		return out;
	}
};
DcMixerManager *DcMixerManager::g_self = nullptr;
#endif

// Son d'essai (L + R + A, marche / arret ; EMI_TONE=1 : des le demarrage) : la 440 Hz continu, regle par le volume
// des voix (le type "plain" suit celui des bruitages : impossible de couper les bruitages sans couper le la), fabrique par calcul dans le fil son et joue par le
// mixeur comme n'importe quel son du jeu (meme chemin jusqu'a la puce), mais sans disque ni decodage. S'il craque
// pendant un chargement ou une sauvegarde, le probleme est en aval des donnees (sortie de l'emulateur ou puce),
// pas dans les fichiers ni dans leur lecture.
class DcToneStream : public Audio::AudioStream {
public:
	DcToneStream() {
		for (int i = 0; i < 1024; i++) _tab[i] = (int16)(7000 * sin(2 * M_PI * i / 1024));
	}
	int readBuffer(int16 *buf, const int n) override {
		const uint32 inc = (uint32)(440.0 * 4294967296.0 / 22050);
		for (int i = 0; i < n; i++) {
			buf[i] = _tab[_ph >> 22];
			_ph += inc;
		}
		return n;
	}
	bool isStereo() const override { return false; }
	int getRate() const override { return 22050; }
	bool endOfData() const override { return false; }
private:
	int16 _tab[1024];
	uint32 _ph = 0;
};
static Audio::SoundHandle g_toneHandle;
void dcTestTone(Audio::Mixer *mx) {
	if (!mx) mx = g_system ? g_system->getMixer() : nullptr;
	if (!mx) return;
	if (mx->isSoundHandleActive(g_toneHandle)) {
		mx->stopHandle(g_toneHandle);
		fputs("SON TEST : la 440 Hz arrete\n", stderr);
	} else {
		mx->playStream(Audio::Mixer::kSpeechSoundType, &g_toneHandle, new DcToneStream(), -1, 255, 0, DisposeAfterUse::YES, true);
		fputs("SON TEST : la 440 Hz en continu, sur le volume des VOIX (L + R + A pour arreter)\n", stderr);
	}
}
void dcTestTone() { dcTestTone(nullptr); }

class OSystem_DC : public ModularMixerBackend, public ModularGraphicsBackend, Common::EventSource {
public:
	OSystem_DC() {
		_fsFactory = new POSIXFilesystemFactory();
	}

	void initBackend() override {
		_timerManager = new DcTimerManager();
		_eventManager = new DefaultEventManager(this);
		_savefileManager = dcCreateVmuSaveManager(); // VMU : premiere carte memoire trouvee (dc_vmu.cpp)
		_graphicsManager = new NullGraphicsManager();
		DcMixerManager *mm = new DcMixerManager();
		mm->init();
		_mixerManager = mm;
		_aica = mm->_ok;
		BaseBackend::initBackend();
	}

	bool pollEvent(Common::Event &event) override {
		((DcTimerManager *)getTimerManager())->check();
		if (!_aica) mixRealTime(); // sans flux AICA : mixeur consomme au rythme du temps reel (horloge des videos)
		else sndReport();
		return dc_input_poll(event);
	}

	// Le mixeur "null" de ScummVM avance d'un bloc fixe (~23 ms de son) a chaque appel, quel que soit le temps ecoule :
	// l'horloge des videos (calee sur leur piste audio) suivait donc le nombre de tours de boucle, pas le temps reel
	// (video au ralenti, moteur qui dort alors qu'il est en retard). On consomme ici exactement le son du a l'heure
	// courante, comme le ferait une carte son (en attendant la sortie AICA).
	void mixRealTime() {
		Audio::MixerImpl *mixer = (Audio::MixerImpl *)_mixerManager->getMixer();
		if (!mixer) return;
		const uint32 rate = mixer->getOutputRate();
		const uint64 now = timer_ms_gettime64();
		if (!_mixStart) { _mixStart = now; _mixedFrames = 0; return; }
		uint64 due = (now - _mixStart) * rate / 1000;
		if (due > _mixedFrames + rate) _mixedFrames = due - rate; // jamais plus d'1 s de rattrapage
		static byte buf[2048 * 4];
		while (_mixedFrames + 256 <= due) {
			uint32 n = (uint32)(due - _mixedFrames);
			if (n > 2048) n = 2048;
			mixer->mixCallback(buf, n * 4);
			_mixedFrames += n;
		}
	}
	uint64 _mixStart = 0, _mixedFrames = 0;
	// Toutes les 3 s : remplissages du flux, plus long intervalle entre deux (au-dela de 278 ms = coupure entendue),
	// temps de mixage, trames ecretees par le mixeur (son sature).
	void sndReport() {
#ifndef EMI_SOFTMIX
		// Toutes les 10 s : tours du fil son (plus long ecart, duree d'un tour), voix lancees / finies / arretees,
		// trous (la tete de lecture a rattrape les donnees : silence), vieux echantillons rejoues (fil son bloque plus
		// de 0,74 s), voix refusees (plus de canal AICA ou de memoire son), maximum simultane.
		static uint64 last = 0;
		const uint64 now = timer_ms_gettime64();
		if (!last) { last = now; return; }
#ifdef EMI_QUIET
		return;
#endif
		if (now - last < 10000) return;
		last = now;
		DcMixerManager *mm = (DcMixerManager *)_mixerManager;
		if (!mm || !mm->_hw) return;
		HwMixer::Stats st = mm->_hw->_st;
		const uint32 calls = g_sndCalls, gap = g_sndMaxGap;
		g_sndCalls = g_sndMaxGap = 0;
		memset(&mm->_hw->_st, 0, sizeof mm->_hw->_st);
		Audio::Mixer *mx = _mixerManager->getMixer();
		const bool speech = mx && mx->hasActiveChannelOfType(Audio::Mixer::kSpeechSoundType);
		fprintf(stderr, "SON %u tours, ecart max %u ms, tour max %u us (moy %u), %u voix lancees, %u finies, %u arretees, %u pauses, %u trous (%u ms), %u vieux, %u refus, max %u voix / %u anneaux%s\n",
			(unsigned)calls, (unsigned)gap, (unsigned)st.maxTickUs, (unsigned)(st.ticks ? st.sumTickUs / st.ticks : 0),
			(unsigned)st.starts, (unsigned)st.finishes, (unsigned)st.stops, (unsigned)st.pauses, (unsigned)st.gaps,
			(unsigned)(st.gapFrames / 22), (unsigned)st.stale, (unsigned)st.refused, (unsigned)st.maxVoices,
			(unsigned)st.maxRings, speech ? ", voix en cours" : "");
		const uint32 js = st.jumps[0] + st.jumps[1] + st.jumps[2] + st.jumps[3];
		const uint32 er = st.endRamps[0] + st.endRamps[1] + st.endRamps[2] + st.endRamps[3];
		if (js || st.volBig || er)
			fprintf(stderr, "SON donnees : %u sauts dans les echantillons (musique %u, effets %u, voix %u, autres %u), %u grands pas de volume lisses, "
				"%u fins coupees net adoucies (effets %u, voix %u, autres %u)\n",
				(unsigned)js, (unsigned)st.jumps[1], (unsigned)st.jumps[2], (unsigned)st.jumps[3], (unsigned)st.jumps[0], (unsigned)st.volBig,
				(unsigned)er, (unsigned)st.endRamps[2], (unsigned)st.endRamps[3], (unsigned)(st.endRamps[0] + st.endRamps[1]));
		fprintf(stderr, "SON puce : %u commandes (departs %u, arrets %u, volume %u, pan %u, frequence %u) ; position lue en retard de %u ms au plus sur l'horloge, donnees depassees de %u ms au plus\n",
			(unsigned)(st.cmds[0] + st.cmds[1] + st.cmds[2] + st.cmds[3] + st.cmds[4]), (unsigned)st.cmds[0], (unsigned)st.cmds[1],
			(unsigned)st.cmds[2], (unsigned)st.cmds[3], (unsigned)st.cmds[4], (unsigned)st.posLagMs, (unsigned)st.timeGapMs);
		{
			static char desc[640];
			mm->_hw->describe(desc, sizeof desc);
			if (desc[0])
				fprintf(stderr, "SON voix en cours :%s\n", desc);
			mm->_hw->describeSlots(desc, sizeof desc);
			if (desc[0])
				fprintf(stderr, "SON voies sans voix :%s\n", desc);
		}
		const uint32 odd = st.odd[0] + st.odd[1] + st.odd[2] + st.odd[3];
		if (odd)
			fprintf(stderr, "SON lectures impaires : %u (musique %u, effets %u, voix %u), trame gardee pour la suivante ; %u trame(s) de silence en fin de son\n",
				(unsigned)odd, (unsigned)st.odd[1], (unsigned)st.odd[2], (unsigned)st.odd[3],
				(unsigned)(st.pads[0] + st.pads[1] + st.pads[2] + st.pads[3]));
		(void)g_sleepMs; (void)g_sleepCalls; g_ioLockWaitMs = 0;
#else
		static uint64 last = 0;
		static int lastPhase = 0;
		{
			// X tenu pendant les 5 premieres secondes : test du son (la manette n'est pas encore lue a l'init du mixeur)
			static uint64 boot = 0;
			static bool done = false;
			const uint64 t = timer_ms_gettime64();
			if (!boot) boot = t;
			if (!done && t - boot < 5000) {
				maple_device_t *dev = maple_enum_type(0, MAPLE_FUNC_CONTROLLER);
				cont_state_t *st = dev ? (cont_state_t *)maple_dev_status(dev) : nullptr;
				if (st && (st->buttons & CONT_X)) {
					done = true;
					g_sndTestStart = t;
					fputs("SON TEST : 4 s de la direct a 44,1 kHz, puis 4 s a 22 kHz sur-echantillonne\n", stderr);
				}
			}
		}
		if (g_sndTestPhase != lastPhase) {
			lastPhase = g_sndTestPhase;
			fprintf(stderr, "SON TEST : %s\n", lastPhase == 1 ? "phase 1, la direct 44,1 kHz" : lastPhase == 2 ? "phase 2, la 22 kHz sur-echantillonne" : "fin, retour au son du jeu");
		}
		const uint64 now = timer_ms_gettime64();
		if (!last) { last = now; return; }
#ifdef EMI_QUIET
		return;
#endif
		if (now - last < 10000) return;
		const uint32 dt = (uint32)(now - last);
		last = now;
		const uint32 calls = g_sndCalls, gap = g_sndMaxGap, us = g_sndMixUs, clip = g_sndClip, late = g_sndLate, jumps = g_sndJumps, lim = g_sndLimit;
		g_sndCalls = g_sndMaxGap = g_sndMixUs = g_sndClip = g_sndLate = g_sndJumps = g_sndLimit = 0;
		Audio::Mixer *mx = _mixerManager->getMixer();
		const bool speech = mx && mx->hasActiveChannelOfType(Audio::Mixer::kSpeechSoundType);
		fprintf(stderr, "SON %u remplissages, ecart max %u ms, %u coupures, mixage %u ms (%u.%u %%), %u trames saturees, %u limitees, %u sauts%s\n",
			(unsigned)calls, (unsigned)gap, (unsigned)late, (unsigned)(us / 1000), (unsigned)(us / 10 / dt), (unsigned)(us / dt % 10),
			(unsigned)clip, (unsigned)lim, (unsigned)jumps, speech ? ", voix en cours" : "");
		if (jumps) {
			fprintf(stderr, "SON sauts : %u en debut de bloc ; pendant musique %u (musique seule %u), effets %u, voix %u\n",
				(unsigned)g_sndJumpEdge, (unsigned)g_sndJumpMus, (unsigned)g_sndJumpOnly, (unsigned)g_sndJumpSfx, (unsigned)g_sndJumpSpk);
		}
		g_sndJumpEdge = g_sndJumpMus = g_sndJumpSfx = g_sndJumpSpk = g_sndJumpOnly = 0;
		// Le profil montre jusqu'a 57 % de processeur inoccupe pendant les changements de scene : qui attend quoi ?
		const uint32 sl = g_sleepMs, sc = g_sleepCalls, il = g_ioLockWaitMs;
		g_sleepMs = g_sleepCalls = 0;
		g_ioLockWaitMs = 0;
		(void)sl; (void)sc; (void)il; // ligne ATTENTE retiree (cause trouvee : limiteur d'images du moteur)
#endif
	}
	bool _aica = false;

	// Entrees declarees au keymapper : sans la manette, il ne connait pas JOY_UP / JOY_A... et ne traduit pas la croix
	// en fleches (les scripts EMI attendent des touches, ex. choix des repliques dans les dialogues).
	Common::HardwareInputSet *getHardwareInputSet() override {
		using namespace Common;
		CompositeHardwareInputSet *set = new CompositeHardwareInputSet();
		set->addHardwareInputSet(new KeyboardHardwareInputSet(defaultKeys, defaultModifiers));
		set->addHardwareInputSet(new JoystickHardwareInputSet(defaultJoystickButtons, defaultJoystickAxes));
		return set;
	}

	Common::MutexInternal *createMutex() override { return new KosMutexInternal(); }

	uint32 getMillis(bool skipRecord = false) override { return (uint32)timer_ms_gettime64(); }

	void delayMillis(uint msecs) override {
		g_sleepMs += msecs;
		g_sleepCalls++;
		thd_sleep(msecs);
	}

	void getTimeAndDate(TimeDate &td, bool skipRecord = false) const override {
		time_t curTime = time(0);
		struct tm t = *localtime(&curTime);
		td.tm_sec = t.tm_sec;
		td.tm_min = t.tm_min;
		td.tm_hour = t.tm_hour;
		td.tm_mday = t.tm_mday;
		td.tm_mon = t.tm_mon;
		td.tm_year = t.tm_year;
		td.tm_wday = t.tm_wday;
	}

	void quit() override { arch_menu(); } // menu du BIOS (exit() figeait l'image sans rendre la main)

	void logMessage(LogMessageType::Type type, const char *message) override {
		// Filtre : un meme message n'est affiche que 2 fois (les warnings repetes par image ralentissent tout).
		uint32 h = 5381;
		for (const char *c = message; *c; c++) h = h * 33 + (byte)*c;
		static struct { uint32 h; uint32 n; } seen[128];
		static int used = 0;
		int idx = -1;
		for (int i = 0; i < used; i++) if (seen[i].h == h) { idx = i; break; }
		if (idx < 0) { idx = used < 128 ? used++ : (int)(h % 128); seen[idx].h = h; seen[idx].n = 0; }
		const uint32 n = ++seen[idx].n;
		if (n > 3) return;
		// 02/12 : les warnings ne s'ecrivent plus sur l'ecran du demarrage (texte blanc sur noir : "LAB : index de ...
		// en memoire son", "LOC : ...") ; ils restent dans le journal. Erreurs et messages d'information : a l'ecran.
		if (type != LogMessageType::kWarning)
			dc_log(message);
		fputs(message, stderr);
		if (n == 3) fputs("  (message repete : suivants masques)\n", stderr);
		fflush(stderr);
		if (type == LogMessageType::kError)
			dc_log_emergency(); // error() : le moteur peut bloquer ensuite (debogueur), le journal part avant
	}
	void fatalError() override {
		dc_log_emergency();
		abort();
	}

	void addSysArchivesToSearchSet(Common::SearchSet &s, int priority) override {}
};

OSystem *OSystem_DC_create() {
	return new OSystem_DC();
}

// Video MPEG en fond (dc_mpeg) : sons en cours (musique...) en pause ; les sons lances pendant la video jouent.
// Seule la musique est coupee (volume 0 pendant la video, remis ensuite) : les effets en cours continuent. Avant,
// tout etait mis en pause : le canon, lance par le script juste avant intro_b, partait a la fin de la video.
void dcGameAudioHold(bool hold) {
	Audio::Mixer *mx = g_system ? g_system->getMixer() : nullptr;
	static int musicVol = -1;
	if (mx) {
		if (hold) {
			musicVol = mx->getVolumeForSoundType(Audio::Mixer::kMusicSoundType);
			mx->setVolumeForSoundType(Audio::Mixer::kMusicSoundType, 0);
		} else if (musicVol >= 0) {
			mx->setVolumeForSoundType(Audio::Mixer::kMusicSoundType, musicVol);
			musicVol = -1;
		}
	}
	g_gameAudioQuiet = false;
	g_gameAudioHold = hold;
	fprintf(stderr, "MPEG : musique du jeu %s (effets et voix du jeu jouent)\n", hold ? "coupee" : "remise");
}

// Fil du jeu, pendant une video en fond : silence sans mixage tant qu'aucun effet ni voix n'existe
void dcGameAudioTick() {
	Audio::Mixer *mx = g_system ? g_system->getMixer() : nullptr;
	if (!mx || !g_gameAudioHold) return;
	g_gameAudioQuiet = !mx->hasActiveChannelOfType(Audio::Mixer::kSFXSoundType) &&
		!mx->hasActiveChannelOfType(Audio::Mixer::kSpeechSoundType);
}

// Essai des videos (dc_mpeg) : tout le son du jeu en pause, puis repris (plus de mixage ni de lecture de musique).
void dcAudioPause(bool pause) {
	Audio::Mixer *mx = g_system ? g_system->getMixer() : nullptr;
	if (mx) mx->pauseAll(pause);
	g_gameAudioPaused = pause;
	fprintf(stderr, "MPEG : son du jeu %s\n", pause ? "en pause" : "repris");
}
