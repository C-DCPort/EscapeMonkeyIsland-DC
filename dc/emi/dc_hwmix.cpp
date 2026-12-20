// EMI-DC : mixage materiel AICA (voir dc_hwmix.h).
//
// Une voix = 1 ou 2 canaux AICA jouant en boucle un anneau de kRing trames. Le SH4 suit la tete de lecture (position
// lue dans la memoire son, mise a jour par le pilote ARM de KOS) et reecrit derriere elle ce qui a ete joue :
//   - "played"  : trames jouees depuis le depart (compteur absolu, la position materielle est modulo kRing) ;
//   - "written" : trames ecrites ; written - played = avance (au plus kRing - kGuard).
// Le flux est lu le plus loin possible en avance (jusqu'a ~0,37 s a 44,1 kHz) : un retard du fil son (chargement,
// decodage d'image) ne s'entend plus. Si le flux n'a plus de donnees pour l'instant (file de voix vide), du silence
// est ecrit juste apres les donnees (sans etre compte) : la puce joue du silence au lieu de vieux echantillons, et les
// donnees suivantes reprennent la ou la tete est arrivee.
// Arret et pause : un fondu de 256 trames est ecrit dans l'anneau juste devant la tete de lecture, suivi de silence ;
// la voix est coupee quand la tete l'a passe (aucune marche, aucun palier de volume). Pour une pause, les donnees
// recouvertes sont gardees ; a la reprise, ce qui restait a jouer est recopie en tete d'anneau, avec un fondu d'entree.
#include "dc_hwmix.h"
#include <stdio.h>
#include "common/mutex.h"
#include <math.h>
#include <string.h>
#include <stdlib.h>

HwMixer::HwMixer(Audio::MixerImpl *mixer, HwHal *hal, int headroom) : _mixer(mixer), _hal(hal), _head(headroom), _lastTick(0) {
	memset(&_st, 0, sizeof _st);
	memset(_v, 0, sizeof _v);
	for (int s = 0; s < kSlots; s++)
		_slotVoice[s] = -1;
	_nFree[0] = _nFree[1] = _ringsUsed = 0;
	_tmp = (int16 *)malloc((kChunk + 2) * 2 * sizeof(int16));
	_deint = (int16 *)malloc(kChunk * sizeof(int16));
	_up = (int16 *)malloc((kChunk + 2) * 2 * sizeof(int16));
	// panoramique d'un son mono : la puce attenue un cote par pas de 3 dB (0..15). Seuils au milieu des pas.
	for (int k = 0; k < 16; k++)
		_panThr[k] = (int32)(65536.0 * pow(10.0, -(3.0 * k + 1.5) / 20.0));
}

HwMixer::~HwMixer() {
	stopAll();
	for (int k = 0; k < 2; k++)
		for (int i = 0; i < _nFree[k]; i++)
			_hal->memFree(_freeRings[k][i]);
	free(_tmp);
	free(_deint);
	free(_up);
}

int HwMixer::activeVoices() const {
	int n = 0;
	for (int i = 0; i < kMaxVoices; i++)
		n += _v[i].used;
	return n;
}

void HwMixer::describe(char *buf, int size) const {
	int o = 0;
	buf[0] = 0;
	for (int i = 0; i < kMaxVoices && o < size - 48; i++) {
		const Voice &v = _v[i];
		if (!v.used)
			continue;
		const char t = v.type == Audio::Mixer::kMusicSoundType ? 'M' : v.type == Audio::Mixer::kSFXSoundType ? 'E' :
		               v.type == Audio::Mixer::kSpeechSoundType ? 'V' : 'A';
		const char *st = v.state == kPlay ? "" : v.state == kFadeStop ? " arret" : v.state == kFadePause ? " pause" : " en pause";
		o += snprintf(buf + o, size - o, " [%c %d Hz c%d", t, v.rate, v.ch[0]);
		if (v.nch == 2)
			o += snprintf(buf + o, size - o, "+%d", v.ch[1]);
		o += snprintf(buf + o, size - o, " vol %d pan %d%s%s]", v.svol[0], v.span[0], st, v.ended ? " fin" : "");
	}
}

// Voies du mixeur sans voix materielle (journal du 01/12 : apres la relance, 0 voix lancees en 10 s alors que la
// musique demarrait) : pourquoi chacune attend (en pause, sans donnees, finie).
void HwMixer::describeSlots(char *buf, int size) {
	int o = 0;
	buf[0] = 0;
	Common::StackLock lock(_mixer->emiMutex());
	const int nSlots = _mixer->emiSlots() < kSlots ? _mixer->emiSlots() : kSlots;
	for (int s = 0; s < nSlots && o < size - 64; s++) {
		Audio::MixerImpl::EmiHwInfo inf;
		if (!_mixer->emiHwInfo(s, inf) || _slotVoice[s] >= 0)
			continue;
		const char t = inf.type == Audio::Mixer::kMusicSoundType ? 'M' : inf.type == Audio::Mixer::kSFXSoundType ? 'E' :
		               inf.type == Audio::Mixer::kSpeechSoundType ? 'V' : 'A';
		o += snprintf(buf + o, size - o, " [%d %c %d Hz%s%s%s vol %d/%d]", s, t, inf.rate, inf.paused ? " en pause" : "",
			inf.starving ? " sans donnees" : "", inf.ended ? " finie" : "", inf.volL, inf.volR);
	}
}

uint32 HwMixer::ringAlloc(uint32 frames) {
	const int k = frames == kRing ? 0 : 1;
	uint32 a = 0;
	if (_nFree[k] > 0)
		a = _freeRings[k][--_nFree[k]];
	else
		a = _hal->memAlloc(frames * 2);
	if (a) {
		_ringsUsed++;
		if ((uint32)_ringsUsed > _st.maxRings)
			_st.maxRings = _ringsUsed;
	}
	return a;
}

void HwMixer::ringFree(uint32 a, uint32 frames) {
	if (!a)
		return;
	const int k = frames == kRing ? 0 : 1;
	_ringsUsed--;
	if (_nFree[k] < kMaxRings)
		_freeRings[k][_nFree[k]++] = a;
	else
		_hal->memFree(a);
}

HwMixer::Voice *HwMixer::newVoice(int slot, const Audio::MixerImpl::EmiHwInfo &inf) {
	Voice *v = nullptr;
	for (int i = 0; i < kMaxVoices; i++)
		if (!_v[i].used) {
			v = &_v[i];
			break;
		}
	if (!v)
		return nullptr;
	memset(v, 0, sizeof *v);
	v->nch = inf.stereo ? 2 : 1;
	v->ring = inf.rate > 32000 ? kRingBig : kRing;
	v->ch[0] = v->ch[1] = -1;
	for (int c = 0; c < v->nch; c++) {
		v->ch[c] = _hal->chnAlloc();
		v->base[c] = v->ch[c] >= 0 ? ringAlloc(v->ring) : 0;
		if (v->ch[c] < 0 || !v->base[c]) {
			for (int k = 0; k <= c; k++) {
				if (v->ch[k] >= 0)
					_hal->chnFree(v->ch[k]);
				ringFree(v->base[k], v->ring);
			}
			return nullptr;
		}
	}
	v->used = true;
	v->slot = slot;
	v->handle = inf.handle;
	v->up = inf.type == Audio::Mixer::kSFXSoundType && inf.rate > 0 && inf.rate <= kUpMaxRate ? 2 : 1;
	v->rate = inf.rate * v->up;
	v->fadeIn = kFadeIn;
	v->vjumps = 0;
	v->first[0] = v->first[1] = 0x7fff;
	v->state = kPlay;
	v->svol[0] = v->svol[1] = v->span[0] = v->span[1] = -1;
	v->type = inf.type;
	targets(*v, inf);
	return v;
}

void HwMixer::freeVoice(Voice &v) {
	// 01/12 (pas des personnages qui craquent) : chaque bruitage termine au journal (les 300 premiers), a rapprocher
	// des lignes "SON lance <nom>" (patch sfxlog) : duree, sauts dans ses echantillons, premier / dernier echantillon
	if (v.type == Audio::Mixer::kSFXSoundType) {
		static int s_n = 0;
		if (s_n < 300) {
			s_n++;
			fprintf(stderr, "SON effet fini : %d Hz, %d voie(s), %u trames (%u ms), %u sauts, debut %d, fin %d, %s\n", v.rate, v.nch,
				(unsigned)v.written, v.rate ? (unsigned)(v.written * 1000 / (uint64)v.rate) : 0u, (unsigned)v.vjumps,
				v.first[0] == 0x7fff ? 0 : v.first[0], (int)v.jh[0][1], v.ended ? "fin du son" : "arrete");
		}
	}
	for (int c = 0; c < v.nch; c++) {
		_st.cmds[1]++;
		_hal->stop(v.ch[c]);
		_hal->chnFree(v.ch[c]);
		ringFree(v.base[c], v.ring);
	}
	free(v.saved);
	v.saved = nullptr;
	if (v.slot >= 0 && _slotVoice[v.slot] == (int)(&v - _v))
		_slotVoice[v.slot] = -1;
	v.used = false;
}

void HwMixer::stopAll() {
	for (int i = 0; i < kMaxVoices; i++)
		if (_v[i].used)
			freeVoice(_v[i]);
}

void HwMixer::targets(Voice &v, const Audio::MixerImpl::EmiHwInfo &inf) {
	int l = inf.volL < 0 ? 0 : inf.volL, r = inf.volR < 0 ? 0 : inf.volR;
	auto av = [this](int x) { int a = (x * _head + 128) >> 8; return a > 255 ? 255 : a; };
	if (v.nch == 2) {
		v.tvol[0] = av(l);
		v.tvol[1] = av(r);
		v.tpan[0] = 0;
		v.tpan[1] = 255;
		return;
	}
	const int mx = l > r ? l : r, mn = l > r ? r : l;
	v.tvol[0] = av(mx);
	int steps = 0;
	if (mx > 0 && mn < mx) {
		const int32 q = (int32)(((int64)mn << 16) / mx);
		while (steps < 15 && q < _panThr[steps])
			steps++;
	}
	v.tpan[0] = steps == 0 ? 128 : (l > r ? 127 - steps * 8 : 128 + steps * 8);
}

void HwMixer::sendVol(Voice &v) {
	// Volume et pan envoyes au plus toutes les kVolGapUs par voix : un son place (volume et balance recalcules a chaque
	// image) ou une rampe envoyaient une commande par tour (3 ms) et par voie au pilote ARM.
	const uint64 now = _hal->nowUs();
	if (v.volUs && now - v.volUs < kVolGapUs)
		return;
	const uint64 el = v.volUs ? now - v.volUs : 3000;
	int slew = (int)(kVolSlew * (el / 3000 ? el / 3000 : 1));
	if (slew > 255)
		slew = 255;
	bool sent = false;
	for (int c = 0; c < v.nch; c++) {
		// la puce applique un volume d'un coup (pas de lissage) : un grand pas = claquement. Rampe.
		int vol = v.tvol[c];
		if (v.svol[c] >= 0 && (vol > v.svol[c] + slew || vol < v.svol[c] - slew)) {
			_st.volBig++;
			vol = vol > v.svol[c] ? v.svol[c] + slew : v.svol[c] - slew;
		}
		if (vol != v.svol[c]) {
			_st.cmds[2]++;
			_hal->setVol(v.ch[c], vol);
			v.svol[c] = vol;
			sent = true;
		}
		if (v.tpan[c] != v.span[c]) {
			_st.cmds[3]++;
			_hal->setPan(v.ch[c], v.tpan[c]);
			v.span[c] = v.tpan[c];
			sent = true;
		}
	}
	if (sent)
		v.volUs = now;
}

void HwMixer::updatePlayed(Voice &v, uint64 now) {
	const uint32 p = _hal->pos(v.ch[0]) % v.ring;
	if (v.posWait) {
		// Le pilote ARM ne traite les commandes et ne relit les positions qu'a chaque tour de sa boucle (~2,3 ms) :
		// juste apres le depart, la position lue peut encore etre celle du son precedent sur ce canal. Elle n'est
		// prise qu'une fois compatible avec le temps ecoule (une vieille valeur plus petite fait au plus quelques
		// centaines de trames d'erreur, sous kGuard).
		const uint64 el = now > v.startUs ? now - v.startUs : 0;
		const uint64 exp = el * (uint64)v.rate / 1000000;
		if (p > exp + 64 && el < 50000)
			return;
		v.posWait = false;
	}
	uint64 d = (p + v.ring - v.lastPos) % v.ring;
	// fil son en retard de plus d'un demi-anneau : la position seule ne dit pas combien de tours ont ete faits
	const uint64 dt = now > v.lastUs ? now - v.lastUs : 0;
	const uint64 expect = dt * (uint64)v.rate / 1000000;
	if (expect > v.ring / 2 && expect > d) {
		const uint64 laps = (expect - d + v.ring / 2) / v.ring;
		if (laps) {
			d += laps * v.ring;
			_st.resyncs++;
		}
	}
	v.played += d;
	v.lastPos = p;
	v.lastUs = now;
	if (v.state == kPlay && now > v.startUs + 100000) {
		// Diagnostic : tete estimee par l'horloge depuis le depart. Si la position lue retarde (pilote ARM debord e de
		// commandes), "played" est sous-estime : on ecrit trop peu, et la puce rejoue de vieux echantillons sans que
		// les compteurs de trous ne le voient.
		const uint64 tp = v.basePlayed + (now - v.startUs) * (uint64)v.rate / 1000000;
		if (tp > v.played) {
			const uint32 ms = (uint32)((tp - v.played) * 1000 / (uint64)v.rate);
			if (ms > _st.posLagMs && ms < 60000)
				_st.posLagMs = ms;
		}
		if (!v.ended && tp > v.written) {
			const uint32 ms = (uint32)((tp - v.written) * 1000 / (uint64)v.rate);
			if (ms > _st.timeGapMs && ms < 60000)
				_st.timeGapMs = ms;
		}
	}
	if (v.played > v.written && !v.ended && v.state == kPlay) {
		// la tete a depasse les donnees : silence (ou vieux echantillons au-dela du silence ecrit)
		_st.gaps++;
		_st.gapFrames += (uint32)(v.played - v.written);
		if (v.played > v.zeroTo)
			_st.stale++;
		const uint64 nw = (v.played + 64 + 1) & ~(uint64)1; // reprise un peu devant la tete
		v.gapZeros += nw - v.written;
		v.written = nw;
		if (v.zeroTo < nw)
			v.zeroTo = nw;
	}
}

void HwMixer::writeRing(Voice &v, const int16 *src, uint32 n, uint64 at) {
	while (n > 0) {
		const uint32 r = (uint32)((at - v.shift) % v.ring);
		uint32 k = v.ring - r;
		if (k > n)
			k = n;
		if (k > kChunk)
			k = kChunk;
		for (int c = 0; c < v.nch; c++) {
			if (src) {
				if (v.nch == 1)
					_hal->memLoad(v.base[c] + r * 2, src, k * 2);
				else {
					for (uint32 i = 0; i < k; i++)
						_deint[i] = src[i * 2 + c];
					_hal->memLoad(v.base[c] + r * 2, _deint, k * 2);
				}
			} else {
				memset(_deint, 0, k * 2);
				_hal->memLoad(v.base[c] + r * 2, _deint, k * 2);
			}
		}
		if (src)
			src += k * v.nch;
		at += k;
		n -= k;
	}
}

void HwMixer::zeroTail(Voice &v) {
	const uint64 ahead = v.written > v.played ? v.written - v.played : 0;
	if (ahead >= 2 * kTail)
		return;
	uint64 end = v.written + kTail;
	const uint64 lim = (v.played + v.ring - kGuard) & ~(uint64)1;
	if (end > lim)
		end = lim;
	const uint64 from = v.zeroTo > v.written ? v.zeroTo : v.written;
	if (from >= end)
		return;
	writeRing(v, nullptr, (uint32)(end - from), from);
	v.zeroTo = end;
}

uint32 HwMixer::refill(Voice &v, uint32 budget) {
	uint32 done = 0;
	while (!v.ended && v.slot >= 0 && v.state == kPlay) {
		const uint64 ahead = v.written > v.played ? v.written - v.played : 0;
		if (ahead + kGuard >= v.ring)
			break;
		uint32 n = (uint32)(v.ring - kGuard - ahead);
		if (n > kChunk)
			n = kChunk;
		if (n > budget - done)
			n = budget - done;
		n &= ~1u;
		if (n < 2)
			break;
		// L'anneau ne recoit que des nombres pairs de trames (alignement 4 octets de la memoire son). Une lecture
		// impaire (fin de bloc ADPCM de la musique, donnees en attente) ajoutait une trame de silence : un petit
		// claquement et un decalage a chaque fois (des centaines par 10 s dans les scenes chargees, en mixage
		// materiel seulement). La derniere trame est maintenant gardee pour la lecture suivante.
		const int pre = v.hasCarry ? 1 : 0;
		if (pre)
			for (int c = 0; c < v.nch; c++)
				_tmp[c] = v.carry[c];
		// sur-echantillonnage : n trames d'anneau = n / 2 trames source (toujours un nombre pair en sortie)
		int got = _mixer->emiHwRead(v.slot, _tmp + pre * v.nch, (int)(n / v.up - pre) * v.nch) / v.nch;
		if (got <= 0 && v.up == 2) {
			Audio::MixerImpl::EmiHwInfo inf0;
			if (!_mixer->emiHwInfo(v.slot, inf0) || inf0.ended) {
				// fin du flux : les kUpTaps / 2 dernieres trames source sont encore dans le filtre, poussees par du silence
				const int fl = kUpTaps / 2;
				for (int i = 0; i < fl * v.nch; i++)
					_tmp[i] = 0;
				upsample(v, _tmp, fl, _up);
				writeRing(v, _up, (uint32)fl * 2, v.written);
				v.written += (uint32)fl * 2;
				done += (uint32)fl * 2;
				for (int c = 0; c < v.nch; c++)
					v.jh[c][1] = 0; // l'anneau finit deja sur la queue du filtre : pas de rampe de fin depuis la source
			}
		}
		if (got <= 0) {
			Audio::MixerImpl::EmiHwInfo inf;
			if (!_mixer->emiHwInfo(v.slot, inf) || inf.ended) {
				v.ended = true;
				if (pre) { // fin du flux : la trame gardee part, completee d'une trame de silence
					for (int c = 0; c < v.nch; c++)
						_tmp[v.nch + c] = 0;
					v.hasCarry = false;
					v.padFrames++;
					_st.pads[v.type == Audio::Mixer::kMusicSoundType ? 1 : v.type == Audio::Mixer::kSFXSoundType ? 2 : v.type == Audio::Mixer::kSpeechSoundType ? 3 : 0]++;
					scanJumps(v, _tmp, 2);
					writeRing(v, _tmp, 2, v.written);
					v.written += 2;
					done += 2;
				}
				// 01/12 (pas des personnages qui craquent) : apres la fin du flux, l'anneau passe au silence. Si le dernier
				// echantillon est loin de 0 (son coupe net, frequent pour les bruitages courts), la marche jusqu'a 0
				// fait un clic. Rampe de kEndRamp trames du dernier echantillon a 0 a la place.
				int32 lastAbs = 0;
				for (int c = 0; c < v.nch; c++) {
					const int32 l = v.jh[c][1] < 0 ? -v.jh[c][1] : v.jh[c][1];
					if (l > lastAbs) lastAbs = l;
				}
				if (lastAbs > 256 && v.written > 0 && v.written - v.played + kGuard + kEndRamp <= v.ring) {
					int16 last[2] = { (int16)v.jh[0][1], (int16)(v.nch > 1 ? v.jh[1][1] : 0) };
					for (int i = 0; i < kEndRamp; i++)
						for (int c = 0; c < v.nch; c++)
							_tmp[i * v.nch + c] = (int16)(last[c] * (kEndRamp - 1 - i) / kEndRamp);
					writeRing(v, _tmp, kEndRamp, v.written);
					v.written += kEndRamp;
					done += kEndRamp;
					_st.endRamps[v.type == Audio::Mixer::kMusicSoundType ? 1 : v.type == Audio::Mixer::kSFXSoundType ? 2 : v.type == Audio::Mixer::kSpeechSoundType ? 3 : 0]++;
				}
				v.realEnd = v.written;
			}
			break;
		}
		got += pre;
		v.hasCarry = false;
		if (v.up == 2) {
			for (int i = 0; v.fadeIn > 0 && i < got; i++, v.fadeIn--) {
				const int g = kFadeIn - v.fadeIn;
				for (int c = 0; c < v.nch; c++)
					_tmp[i * v.nch + c] = (int16)(_tmp[i * v.nch + c] * g / kFadeIn);
			}
			scanJumps(v, _tmp, got);
			upsample(v, _tmp, got, _up);
			writeRing(v, _up, (uint32)got * 2, v.written);
			v.written += (uint32)got * 2;
			done += (uint32)got * 2;
			continue;
		}
		if (got & 1) {
			got--;
			for (int c = 0; c < v.nch; c++)
				v.carry[c] = _tmp[got * v.nch + c];
			v.hasCarry = true;
			_st.odd[v.type == Audio::Mixer::kMusicSoundType ? 1 : v.type == Audio::Mixer::kSFXSoundType ? 2 : v.type == Audio::Mixer::kSpeechSoundType ? 3 : 0]++;
			if (got == 0)
				continue;
		}
		for (int i = 0; v.fadeIn > 0 && i < got; i++, v.fadeIn--) {
			const int g = kFadeIn - v.fadeIn;
			for (int c = 0; c < v.nch; c++)
				_tmp[i * v.nch + c] = (int16)(_tmp[i * v.nch + c] * g / kFadeIn);
		}
		scanJumps(v, _tmp, got);
		writeRing(v, _tmp, (uint32)got, v.written);
		v.written += (uint32)got;
		done += (uint32)got;
	}
	zeroTail(v);
	_st.decoded += done;
	return done;
}

// Diagnostic : sauts brusques dans les echantillons du flux (meme critere que tools/emi_wvc et l'ancien mixeur :
// derivee seconde > 3000 et > 12 fois sa moyenne glissante). Si le journal n'en montre pas alors que ca craque, ce
// qui est envoye a la puce est propre : le craquement est ailleurs (sortie de l'emulateur...).
void HwMixer::scanJumps(Voice &v, const int16 *x, int n) {
	for (int c = 0; c < v.nch; c++) {
		int32 a = v.jh[c][0], b = v.jh[c][1], mean = v.jmean[c], hold = v.jhold[c];
		uint32 j = 0;
		for (int i = 0; i < n; i++) {
			const int32 y = x[i * v.nch + c];
			int32 d = a - 2 * b + y;
			if (d < 0) d = -d;
			if (hold > 0) hold--;
			else if (d > 3000 && d > 12 * (mean >> 4)) { j++; hold = 32; }
			mean += (16 * d - mean) >> 9;
			a = b; b = y;
		}
		v.jh[c][0] = a; v.jh[c][1] = b; v.jmean[c] = mean; v.jhold[c] = hold;
		v.vjumps += j;
		if (v.first[c] == 0x7fff && n > 0) v.first[c] = x[c];
		const int t = v.type == Audio::Mixer::kMusicSoundType ? 1 : v.type == Audio::Mixer::kSFXSoundType ? 2 : v.type == Audio::Mixer::kSpeechSoundType ? 3 : 0;
		_st.jumps[t] += j;
	}
}

// x2 par filtre demi-bande (12 coefficients, gain 1 : somme 32768) : trame paire = echantillon source (retarde de
// kUpTaps / 2 - 1), trame impaire = interpolee. Plat jusqu'a ~8 kHz, images au-dessus de 14 kHz a -40 dB et plus.
void HwMixer::upsample(Voice &v, const int16 *src, int n, int16 *dst) {
	static const int32 h[kUpTaps] = { -86, 379, -1079, 2543, -5848, 20475, 20475, -5848, 2543, -1079, 379, -86 };
	const int H = kUpTaps - 1;
	for (int c = 0; c < v.nch; c++) {
		int16 *hist = v.uh[c];
		for (int i = 0; i < n; i++) {
			// fenetre : hist[0..H-1] puis la trame courante
			int32 acc = h[H] * src[i * v.nch + c];
			for (int k = 0; k < H; k++)
				acc += h[k] * hist[k];
			acc = (acc + 16384) >> 15;
			if (acc > 32767) acc = 32767; else if (acc < -32768) acc = -32768;
			dst[(2 * i) * v.nch + c] = hist[kUpTaps / 2 - 1];
			dst[(2 * i + 1) * v.nch + c] = (int16)acc;
			memmove(hist, hist + 1, (H - 1) * sizeof(int16));
			hist[H - 1] = src[i * v.nch + c];
		}
	}
}

void HwMixer::startHw(Voice &v) {
	for (int c = 0; c < v.nch; c++) {
		v.svol[c] = v.tvol[c];
		v.span[c] = v.tpan[c];
	}
	_hal->start(v.nch, v.ch, v.base, v.ring, v.rate, v.tvol, v.tpan);
	v.lastPos = 0;
	v.lastUs = v.startUs = _hal->nowUs();
	v.basePlayed = v.played;
	v.posWait = true;
	_st.cmds[0]++;
}

// Fondu de sortie devant la tete : [debut, debut + kFadeOut) attenue jusqu'a 0, puis kTail trames de silence.
// keep : pause, on garde ce que le silence recouvre (repris a la reprise).
void HwMixer::fadeOut(Voice &v, bool keep) {
	uint64 from = (v.played + (uint64)v.rate * kMarginMs / 1000 + 64 + 1) & ~(uint64)1;
	uint32 len = 0;
	if (v.written > from) {
		const uint64 avail = v.written - from;
		len = avail < (uint64)kFadeOut ? (uint32)avail & ~1u : (uint32)kFadeOut;
	} else if (v.written > v.played) {
		from = v.written; // presque plus de donnees : silence deja derriere (zeroTail)
	}
	// 1. le fondu (urgent : la tete arrive dans ~kMargin trames)
	if (len) {
		for (int c = 0; c < v.nch; c++) {
			const uint32 r = (uint32)((from - v.shift) % v.ring);
			const uint32 k1 = len < v.ring - r ? len : v.ring - r;
			_hal->memRead(v.base[c] + r * 2, _deint, k1 * 2);
			if (len > k1)
				_hal->memRead(v.base[c], _deint + k1, (len - k1) * 2);
			for (uint32 i = 0; i < len; i++)
				_deint[i] = (int16)((int32)_deint[i] * (int32)(len - 1 - i) / (int32)len);
			_hal->memLoad(v.base[c] + r * 2, _deint, k1 * 2);
			if (len > k1)
				_hal->memLoad(v.base[c], _deint + k1, (len - k1) * 2);
		}
	}
	const uint64 stop = from + len;
	// 2. pause : sauvegarde de ce qui va etre recouvert de silence
	uint64 zEnd = stop + kStopZone;
	const uint64 lim = (v.played + v.ring - kGuard) & ~(uint64)1;
	if (zEnd > lim)
		zEnd = lim;
	free(v.saved);
	v.saved = nullptr;
	v.savedFrames = 0;
	if (keep && v.written > stop) {
		const uint64 sEnd = v.written < zEnd ? v.written : zEnd;
		const uint32 n = (uint32)(sEnd - stop);
		v.saved = (int16 *)malloc(n * v.nch * sizeof(int16));
		if (v.saved) {
			for (int c = 0; c < v.nch; c++) {
				for (uint32 o = 0; o < n; o += kChunk) {
					const uint32 k = n - o < (uint32)kChunk ? n - o : (uint32)kChunk;
					const uint32 r = (uint32)((stop + o - v.shift) % v.ring);
					const uint32 k1 = k < v.ring - r ? k : v.ring - r;
					_hal->memRead(v.base[c] + r * 2, _deint, k1 * 2);
					if (k > k1)
						_hal->memRead(v.base[c], _deint + k1, (k - k1) * 2);
					for (uint32 i = 0; i < k; i++)
						v.saved[(o + i) * v.nch + c] = _deint[i];
				}
			}
			v.savedFrames = n;
		}
	}
	// 3. silence apres le fondu
	if (zEnd > stop)
		writeRing(v, nullptr, (uint32)(zEnd - stop), stop);
	v.stopAt = stop;
	if (!keep || !v.saved) {
		// donnees au-dela perdues (arret, ou pause sans memoire : reprise sur du silence)
		if (v.written > stop)
			v.written = stop;
	}
	if (v.zeroTo < zEnd)
		v.zeroTo = zEnd;
}

void HwMixer::resume(Voice &v) {
	// ce qui restait a jouer (depuis la fin du fondu) passe en tete d'anneau : la puce repart de la position 0
	const uint64 p = v.stopAt;
	if (v.written < p)
		v.written = p;
	uint32 un = (uint32)(v.written - p);
	if (un > v.ring - kGuard)
		un = v.ring - kGuard;
	const uint32 sv = v.saved ? (v.savedFrames < un ? v.savedFrames : un) : 0;
	int16 *_back = un ? (int16 *)malloc(un * sizeof(int16)) : nullptr; // rare (reprise apres pause) : pas de tampon fixe
	if (!_back)
		un = 0; // plus de memoire : reprise sur du silence
	for (int c = 0; c < v.nch && un; c++) {
		for (uint32 i = 0; i < sv; i++)
			_back[i] = v.saved[i * v.nch + c];
		if (un > sv) {
			const uint32 r0 = (uint32)((p + sv - v.shift) % v.ring), m = un - sv;
			const uint32 k1 = m < v.ring - r0 ? m : v.ring - r0;
			_hal->memRead(v.base[c] + r0 * 2, _back + sv, k1 * 2);
			if (m > k1)
				_hal->memRead(v.base[c], _back + sv + k1, (m - k1) * 2);
		}
		for (uint32 i = 0; i < (uint32)kFadeIn && i < un; i++)
			_back[i] = (int16)((int32)_back[i] * (int32)i / kFadeIn);
		for (uint32 o = 0; o < un; o += kChunk) {
			const uint32 k = un - o < (uint32)kChunk ? un - o : (uint32)kChunk;
			_hal->memLoad(v.base[c] + o * 2, _back + o, k * 2);
		}
	}
	free(_back);
	free(v.saved);
	v.saved = nullptr;
	v.savedFrames = 0;
	v.shift = p;
	v.played = p;
	v.written = p + un;
	v.zeroTo = v.written;
	if (v.ended && v.realEnd > v.written)
		v.realEnd = v.written;
	v.state = kPlay;
	zeroTail(v);
	startHw(v);
	_st.resumes++;
}

void HwMixer::detach(Voice &v) {
	if (v.slot >= 0 && _slotVoice[v.slot] == (int)(&v - _v))
		_slotVoice[v.slot] = -1;
	v.slot = -1;
	_st.stops++;
	if (v.state == kPaused) {
		freeVoice(v);
		return;
	}
	if (v.state == kPlay)
		fadeOut(v, false);
	v.state = kFadeStop;
	free(v.saved);
	v.saved = nullptr;
}

void HwMixer::reportPlayed(Voice &v) {
	uint64 real = v.played;
	if (v.state != kPlay && real > v.stopAt)
		real = v.stopAt;
	if (v.ended && real > v.realEnd)
		real = v.realEnd;
	const uint64 sub = v.gapZeros + v.padFrames;
	real = real > sub ? real - sub : 0;
	_mixer->emiHwPlayed(v.slot, real / (uint64)v.up); // trames source
}

void HwMixer::tick() {
	const uint64 t0 = _hal->nowUs();
	Common::StackLock lock(_mixer->emiMutex());

	// 1. ou en sont les tetes de lecture
	for (int i = 0; i < kMaxVoices; i++)
		if (_v[i].used && _v[i].state != kPaused)
			updatePlayed(_v[i], t0);

	// 2. voies du mixeur -> voix
	const int nSlots = _mixer->emiSlots() < kSlots ? _mixer->emiSlots() : kSlots;
	// budget : base + 2 fois ce que toutes les voix ont joue depuis le tour precedent (rattrapage apres un retard)
	uint64 dt = _lastTick && t0 > _lastTick ? t0 - _lastTick : 0;
	if (dt > 1000000)
		dt = 1000000;
	_lastTick = t0;
	uint64 rates = 0;
	for (int i = 0; i < kMaxVoices; i++)
		if (_v[i].used && _v[i].state == kPlay && !_v[i].ended)
			rates += (uint64)_v[i].rate;
	uint32 budget = kTickBudget + (uint32)(2 * rates * dt / 1000000);
	for (int s = 0; s < nSlots; s++) {
		Audio::MixerImpl::EmiHwInfo inf;
		const bool has = _mixer->emiHwInfo(s, inf);
		int vi = _slotVoice[s];
		if (vi >= 0 && (!has || inf.handle != _v[vi].handle)) {
			detach(_v[vi]);
			vi = -1;
		}
		if (!has)
			continue;
		if (vi < 0) {
			if (inf.paused || inf.starving)
				continue; // pas encore de donnees : on attend
			Voice *nv = newVoice(s, inf);
			if (!nv) {
				_st.refused++;
				continue;
			}
			_slotVoice[s] = (int)(nv - _v);
			refill(*nv, kFirst); // amorce hors budget : un son demande part tout de suite
			if (nv->written == 0) {
				const bool ended = nv->ended;
				nv->slot = -1; // rien n'a ete joue : pas de fondu
				_slotVoice[s] = -1;
				freeVoice(*nv);
				if (ended)
					_mixer->emiHwFinish(s, inf.handle);
				continue;
			}
			startHw(*nv);
			_st.starts++;
			continue;
		}
		Voice &v = _v[vi];
		targets(v, inf);
		if (inf.paused && v.state == kPlay) {
			fadeOut(v, true);
			v.state = kFadePause;
			_st.pauses++;
		} else if (!inf.paused && v.state == kPaused) {
			resume(v);
		}
		if (inf.rate * v.up != v.rate && inf.rate > 0) {
			v.rate = inf.rate * v.up;
			for (int c = 0; c < v.nch; c++) {
				_st.cmds[4]++;
				_hal->setFreq(v.ch[c], v.rate);
			}
		}
	}

	// 3. remplissage, les voies les moins en avance (en temps) d'abord
	int order[kMaxVoices], n = 0;
	for (int i = 0; i < kMaxVoices; i++) {
		const Voice &v = _v[i];
		if (!v.used || v.slot < 0 || v.state != kPlay || v.ended)
			continue;
		const uint64 key = (v.written - v.played) * 1000 / (uint64)v.rate;
		int j = n++;
		while (j > 0) {
			const Voice &w = _v[order[j - 1]];
			if ((w.written - w.played) * 1000 / (uint64)w.rate <= key)
				break;
			order[j] = order[j - 1];
			j--;
		}
		order[j] = i;
	}
	for (int k = 0; k < n && budget > 0; k++)
		budget -= refill(_v[order[k]], budget);
	for (int i = 0; i < kMaxVoices; i++)
		if (_v[i].used && _v[i].state == kPlay)
			zeroTail(_v[i]); // meme sans budget, et apres la fin du flux : jamais de vieux echantillons

	// 4. fins, coupures apres fondu, volumes, temps joue
	int act = 0;
	for (int i = 0; i < kMaxVoices; i++) {
		Voice &v = _v[i];
		if (!v.used)
			continue;
		if (v.state == kPlay && v.slot >= 0 && v.ended && v.played >= v.realEnd) {
			_mixer->emiHwFinish(v.slot, v.handle);
			freeVoice(v);
			_st.finishes++;
			continue;
		}
		if ((v.state == kFadeStop || v.state == kFadePause) && v.played >= v.stopAt + 16) {
			if (v.state == kFadeStop) {
				freeVoice(v);
				continue;
			}
			for (int c = 0; c < v.nch; c++) {
				_st.cmds[1]++;
				_hal->stop(v.ch[c]);
			}
			v.state = kPaused;
		}
		if (v.state != kPaused)
			sendVol(v);
		if (v.slot >= 0)
			reportPlayed(v);
		act++;
	}
	if ((uint32)act > _st.maxVoices)
		_st.maxVoices = act;
	const uint32 us = (uint32)(_hal->nowUs() - t0);
	_st.ticks++;
	_st.sumTickUs += us;
	if (us > _st.maxTickUs)
		_st.maxTickUs = us;
}
