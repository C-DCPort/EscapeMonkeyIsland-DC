// EMI-DC : mixage materiel. Chaque voie du mixeur ScummVM est jouee par sa propre voix AICA (2 pour un son stereo),
// chacune avec son anneau PCM 16 bits en memoire son, rempli par le SH4 : plus de mixage logiciel, plus de conversion
// de frequence, plus de limiteur. L'AICA additionne, reechantillonne et regle volume et panoramique elle-meme.
//
// Le moteur (dc_hwmix.cpp) ne parle a la puce qu'a travers HwHal : implementation KOS dans dc_backend.cpp, AICA
// simulee pour les essais sur PC (tools/tests/hwmix_test.cpp).
#ifndef DC_HWMIX_H
#define DC_HWMIX_H

#include "audio/mixer_intern.h"

struct HwHal {
	virtual ~HwHal() {}
	virtual int chnAlloc() = 0;                                   // -1 si plus de voix
	virtual void chnFree(int ch) = 0;
	virtual uint32 memAlloc(uint32 bytes) = 0;                    // adresse en memoire son, 0 si echec
	virtual void memFree(uint32 addr) = 0;
	virtual void memLoad(uint32 dst, const void *src, uint32 bytes) = 0; // bytes multiple de 4, dst aligne sur 4
	virtual void memRead(uint32 src, void *dst, uint32 bytes) = 0;
	// demarre n voix ensemble (meme instant), PCM 16 bits en boucle sur [0, len) trames, position 0
	virtual void start(int n, const int *ch, const uint32 *base, uint32 len, int freq, const int *vol, const int *pan) = 0;
	virtual void stop(int ch) = 0;
	virtual void setVol(int ch, int vol) = 0;                     // 0..255, lineaire en amplitude
	virtual void setPan(int ch, int pan) = 0;                     // 0 gauche, 128 centre, 255 droite
	virtual void setFreq(int ch, int freq) = 0;
	virtual uint32 pos(int ch) = 0;                               // trame en cours de lecture, 0..len-1
	virtual uint64 nowUs() = 0;
};

class HwMixer {
public:
	enum {
		kRing = 16384,   // trames par anneau (32 Ko) jusqu'a 32 kHz : 0,74 s a 22 kHz
		kRingBig = 32768, // au-dessus (musique 44,1 kHz) : 64 Ko, 0,74 s aussi
		kGuard = 512,    // jamais ecrire a moins de kGuard trames derriere la tete de lecture
		kChunk = 4096,   // lecture du flux par morceaux
		kFirst = 2048,   // amorce avant de lancer la voix
		kTail = 2048,    // silence ecrit apres les donnees quand l'avance est faible (flux en attente, fin)
		kTickBudget = 3072, // trames lues au plus par tour, toutes voies, en plus de 2 fois ce qui a ete joue depuis le
		                    // tour precedent : pas de rafale de decodage (MP3) qui tiendrait le verrou du mixeur
		kFadeIn = 64,
		kEndRamp = 64,  // rampe vers 0 apres la fin d'un son coupe net (trames, paire)
		kFadeOut = 256,  // fondu de sortie ecrit dans l'anneau, juste devant la tete de lecture
		kMarginMs = 10,  // distance tete -> debut du fondu : position lue jusqu'a ~2,3 ms en retard, plus le temps de
		                 // l'ecrire avant que la puce y arrive
		kStopZone = 4096, // silence ecrit apres le fondu (marge si le fil son tarde a couper la voix)
		kMaxVoices = 48,
		kSlots = 32,
		kMaxRings = 56,
		kVolSlew = 16,   // pas de volume maximal par tranche de 3 ms (sur 255) : une coupure de volume devient une rampe de ~50 ms
		kUpTaps = 12,    // filtre demi-bande du sur-echantillonnage des bruitages (memes coefficients que l'ancien mixage)
		kUpMaxRate = 24000, // bruitages jusqu'a cette frequence : sur-echantillonnes x2
		kVolGapUs = 10000 // au plus un envoi de volume / pan toutes les 10 ms par voix (moins de commandes au pilote ARM)
	};
	HwMixer(Audio::MixerImpl *mixer, HwHal *hal, int headroom = 192);
	~HwMixer();
	void tick();          // a appeler toutes les ~3 ms (fil son)
	void stopAll();

	struct Stats {
		uint32 ticks, maxTickUs, sumTickUs, decoded;
		uint32 starts, finishes, stops, pauses, resumes;
		uint32 gapFrames, gaps, stale, resyncs, refused, maxVoices, maxRings;
		uint32 jumps[4];  // sauts brusques DANS les echantillons envoyes a la puce, par type (0 autre, 1 musique, 2 effets, 3 voix)
		uint32 volBig;    // changements de volume demandes par le jeu de plus de kVolSlew d'un coup (lisses)
		uint32 pads[4];   // trames de silence inserees (lecture impaire en fin de flux), par type
		uint32 posLagMs;   // retard max de la position lue (pilote ARM) sur l'horloge, voix en cours
		uint32 timeGapMs;  // depassement max des donnees ecrites estime par l'horloge (vieux echantillons possibles)
		uint32 cmds[5];    // commandes envoyees au pilote ARM : departs, arrets, volume, pan, frequence
		uint32 odd[4];    // lectures impaires (une trame gardee pour la suivante ; avant : une trame de silence)
		uint32 endRamps[4]; // fins de son brusques (dernier echantillon loin de 0) adoucies par une rampe, par type
	};
	Stats _st;
	int activeVoices() const;
	void describe(char *buf, int size) const; // voix en cours (journal) : type, frequence, canaux AICA, etat, volume
	void describeSlots(char *buf, int size); // voies du mixeur qui attendent sans voix materielle (journal)
	int ringsUsed() const { return _ringsUsed; }

private:
	enum { kPlay, kFadeStop, kFadePause, kPaused };
	struct Voice {
		bool used, ended;
		int state;
		int slot;          // -1 : detachee (voie du mixeur disparue), seulement la rampe d'arret
		uint32 handle;
		int nch, ch[2];
		uint32 base[2];
		uint32 ring;       // trames par anneau (kRing ou kRingBig)
		int rate;
		uint64 written, played, shift, zeroTo, gapZeros, realEnd, padFrames;
		int16 carry[2];    // derniere trame d'une lecture impaire, gardee pour la suivante (pas de trame de silence)
		bool hasCarry;
		uint32 lastPos;
		uint64 lastUs, startUs;
		uint64 volUs;      // dernier envoi de volume / pan (au plus un tous les kVolGapUs par voix)
		uint64 basePlayed; // trames jouees au depart (startHw) : estimation de la tete par l'horloge (diagnostic)
		bool posWait;      // depart pas encore pris en compte par le pilote ARM : position lue = celle de l'ancien son
		int fadeIn;
		uint64 stopAt;     // fin du fondu de sortie : coupure quand la tete l'a depasse
		int16 *saved;      // pause : donnees recouvertes par le silence apres le fondu (entrelacees)
		uint32 savedFrames;
		int tvol[2], tpan[2]; // volume / pan voulus
		int svol[2], span[2]; // envoyes a la puce
		int type;          // Mixer::SoundType
		int32 jh[2][2], jmean[2], jhold[2]; // detecteur de sauts (historique, moyenne x16, attente)
		uint32 vjumps;     // sauts de cette voix (journal "SON effet fini")
		int16 first[2];    // premier echantillon ecrit (journal)
		// 02/12 (pas qui craquent) : bruitages a 22 kHz sur-echantillonnes x2 (demi-bande) avant l'anneau, joues a
		// 44,1 kHz : la puce interpole lineairement un son a 22 kHz (images au-dessus de 11 kHz, aigus "qui craquent"
		// sur les attaques des pas ; l'ancien mixage logiciel filtrait deja ainsi). up : 1 ou 2 ; rate = frequence
		// de l'anneau (source x up) ; written / played en trames d'anneau.
		int up;
		int16 uh[2][kUpTaps - 1]; // historique du filtre (trames source), par canal
	};
	int16 *_up;       // sortie du sur-echantillonnage (kChunk trames stereo)
	void upsample(Voice &v, const int16 *src, int n, int16 *dst); // n trames source -> 2n trames
	Audio::MixerImpl *_mixer;
	HwHal *_hal;
	int _head;
	uint64 _lastTick;
	Voice _v[kMaxVoices];
	int _slotVoice[kSlots];
	uint32 _freeRings[2][kMaxRings]; // anneaux liberes, gardes pour reutilisation : [0] kRing, [1] kRingBig
	int _nFree[2], _ringsUsed;
	int16 *_tmp;      // kChunk trames stereo
	int16 *_deint;    // kChunk echantillons
	int32 _panThr[16];

	uint32 ringAlloc(uint32 frames);
	void ringFree(uint32 a, uint32 frames);
	Voice *newVoice(int slot, const Audio::MixerImpl::EmiHwInfo &inf);
	void freeVoice(Voice &v);
	void targets(Voice &v, const Audio::MixerImpl::EmiHwInfo &inf);
	void sendVol(Voice &v);
	void updatePlayed(Voice &v, uint64 now);
	void writeRing(Voice &v, const int16 *src, uint32 n, uint64 at);
	void zeroTail(Voice &v);
	uint32 refill(Voice &v, uint32 budget);
	void startHw(Voice &v);
	void resume(Voice &v);
	void detach(Voice &v);
	void fadeOut(Voice &v, bool keep);
	void reportPlayed(Voice &v);
	void scanJumps(Voice &v, const int16 *x, int n);
};

#endif
