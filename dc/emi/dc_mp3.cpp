// Flux MP3 pour ScummVM sur Dreamcast, avec minimp3 (dc/third_party/minimp3, CC0).
// - lecture anticipee du fichier par un fil dedie (anneau de 128 Ko, environ 8 s de musique) : le fil audio ne
//   touche jamais le disque, et un chargement du jeu (menu des options...) ne fait plus sauter la musique ;
//   si l'anneau est vide malgre tout, le decodeur sort du silence au lieu de s'arreter ;
// - index des trames deja decodees (decalage de chaque trame) : un retour en arriere (boucle de la musique) repart
//   de quelques trames avant la cible (reservoir de bits, recouvrement MDCT, filtres) ;
// - en avant d'une position jamais lue : decodage sans sortie jusqu'a la trame voulue.
#define MINIMP3_IMPLEMENTATION
#define MINIMP3_ONLY_MP3
#define MINIMP3_NO_SIMD
#include "../third_party/minimp3/minimp3.h"

#include "dc_mp3.h"
#include "common/array.h"
#include "common/endian.h"
#include "common/textconsole.h"
#include <string.h>
#include <stdlib.h>

#ifdef _arch_dreamcast
#include <kos/thread.h>
#include <kos/mutex.h>
#include <kos/cond.h>
#include <arch/timer.h>
#else // test sur PC (tools)
#include <thread>
#include <mutex>
#include <condition_variable>
#include <chrono>
#endif

#ifdef _arch_dreamcast
void dc_thread_dump(const char *why); // dc_console.cpp
#endif

namespace {

// 04/12 : pendant une video en fond, la musique du jeu (volume 0) rend l'anneau de sa lecture anticipee (128 Ko) :
// dcMusicSuspend(true) avant le choix de la taille de la video, dcMusicSuspend(false) a la fin. Le flux sort du
// silence sans avancer pendant la video et reprend ou il en etait (anneau repris et relu par son fil son).
volatile bool g_musicSuspended = false;
class Mp3Prefetch;
Mp3Prefetch *g_musicList = nullptr; // lectures anticipees des musiques ADPCM (DcImaStream)
#ifdef _arch_dreamcast
mutex_t g_musicListMtx = MUTEX_INITIALIZER;
#define MUSIC_LIST_LOCK() mutex_lock(&g_musicListMtx)
#define MUSIC_LIST_UNLOCK() mutex_unlock(&g_musicListMtx)
#else
std::mutex g_musicListMtx;
#define MUSIC_LIST_LOCK() g_musicListMtx.lock()
#define MUSIC_LIST_UNLOCK() g_musicListMtx.unlock()
#endif

// ---- Lecture anticipee : un fil lit le fichier dans un anneau, le decodeur y puise ----
// L'etat partage vit dans un bloc libere par le dernier des deux (le flux peut etre detruit par le fil audio pendant
// qu'une lecture disque est en cours : pas d'attente du fil de lecture).
class Mp3Prefetch {
public:
	enum { kRing = 128 * 1024, kChunk = 16 * 1024 };

	static Mp3Prefetch *start(Common::SeekableReadStream *in, bool owns, int64 pos) {
		Mp3Prefetch *p = new Mp3Prefetch(in, owns, pos);
		if (!p->_threadOk) { p->_refs = 1; return p; } // pas de RAM pour l'anneau : lecture directe des le debut
#ifdef _arch_dreamcast
		kthread_attr_t a;
		memset(&a, 0, sizeof a);
		a.create_detached = true;
		a.stack_size = 16 * 1024;
		a.prio = PRIO_DEFAULT - 1; // sous le fil audio (PRIO_DEFAULT - 2), au-dessus du jeu
		a.label = "mp3 lecture";
		if (!thd_create_ex(&a, &Mp3Prefetch::threadMain, p)) { p->_refs = 1; p->_threadOk = false; }
#else
		std::thread(&Mp3Prefetch::threadMain, p).detach();
#endif
		return p;
	}
	// le decodeur rend la main : le fil de lecture libere tout en sortant
	void release() {
		lock();
		_stop = true;
		const bool last = --_refs == 0;
		signal();
		unlock();
		if (last) destroy();
	}
	// musique : inscrite pour rendre son anneau pendant les videos (dcMusicSuspend)
	void registerMusic() {
		MUSIC_LIST_LOCK();
		_listNext = g_musicList;
		g_musicList = this;
		_listed = true;
		MUSIC_LIST_UNLOCK();
	}
	// anneau rendu (contenu perdu) ; rend les octets liberes
	size_t dropRing() {
		lock();
		size_t n = 0;
		if (_ring && _threadOk) {
			free(_ring);
			_ring = nullptr;
			n = kRing;
		}
		_head = _tail = _count = 0;
		_gen++;
		unlock();
		return n;
	}
	// anneau repris (false : pas de RAM, nouvel essai au prochain appel)
	bool restoreRing() {
		lock();
		if (!_ring && _threadOk) _ring = (byte *)malloc(kRing);
		const bool ok = _ring != nullptr || !_threadOk;
		if (ok) signal();
		unlock();
		return ok;
	}
	static size_t dropAllMusicRings() {
		size_t n = 0;
		MUSIC_LIST_LOCK();
		for (Mp3Prefetch *p = g_musicList; p; p = p->_listNext) n += p->dropRing();
		MUSIC_LIST_UNLOCK();
		return n;
	}
	// repositionnement : vide l'anneau, le fil relit depuis pos
	void seek(int64 pos) {
		lock();
		_gen++;
		_seekPos = pos;
		_seekPending = true;
		_head = _tail = _count = 0;
		_eof = false;
		signal();
		unlock();
	}
	// copie au plus n octets ; attend au plus waitMs s'il n'y a rien. *eof : fin du fichier atteinte et anneau vide.
	int read(byte *dst, int n, int waitMs, bool *eof) {
		lock();
		if (!_threadOk) { unlock(); return directRead(dst, n, eof); }
		int waited = 0;
		while (_count == 0 && !_eof && waited < waitMs) {
			waitSignal(5);
			waited += 5;
		}
		int got = 0;
		while (got < n && _count > 0 && _ring) {
			int c = n - got;
			if (c > _count) c = _count;
			if (c > kRing - _tail) c = kRing - _tail;
			memcpy(dst + got, _ring + _tail, c);
			_tail = (_tail + c) % kRing;
			_count -= c;
			got += c;
		}
		*eof = _eof && _count == 0;
		if (got) signal();
		unlock();
		return got;
	}

private:
	Common::SeekableReadStream *_in;
	bool _owns;
	byte *_ring;
	byte *_chunk = nullptr;
	int _head = 0, _tail = 0, _count = 0;
	bool _eof = false, _stop = false, _seekPending = true, _threadOk = true;
	int64 _seekPos;
	uint32 _gen = 0;
	int _refs = 2;
	Mp3Prefetch *_listNext = nullptr;
	bool _listed = false;
#ifdef _arch_dreamcast
	mutex_t _m;
	condvar_t _cv;
	void lock() { mutex_lock(&_m); }
	void unlock() { mutex_unlock(&_m); }
	void signal() { cond_broadcast(&_cv); }
	void waitSignal(int ms) { cond_wait_timed(&_cv, &_m, ms); }
#else
	std::mutex _m;
	std::condition_variable_any _cv;
	void lock() { _m.lock(); }
	void unlock() { _m.unlock(); }
	void signal() { _cv.notify_all(); }
	void waitSignal(int ms) { _cv.wait_for(_m, std::chrono::milliseconds(ms)); }
#endif

	Mp3Prefetch(Common::SeekableReadStream *in, bool owns, int64 pos) : _in(in), _owns(owns), _seekPos(pos) {
		// anneau et tampon de lecture du fil pris ici : avant (01/12, journal de la chambre forte), le
		// tampon de 16 Ko etait pris par le fil au demarrage ; RAM basse -> refus, le decodeur passait a la lecture
		// directe du fichier, qui reprenait ou le fil s'etait arrete (jusqu'a 128 Ko plus loin, pas sur une limite de
		// bloc) en jetant l'anneau : musique faite de blocs decales, gresillement continu (700 a 1000 sauts / 10 s)
		// (02/12 : deux blocs separes, pas un seul de 144 Ko : le tas morcele en a plus facilement deux petits)
		_ring = (byte *)malloc(kRing);
		_chunk = _ring ? (byte *)malloc(kChunk) : nullptr;
		if (_ring && !_chunk) { free(_ring); _ring = nullptr; }
#ifdef _arch_dreamcast
		mutex_init(&_m, MUTEX_TYPE_NORMAL);
		cond_init(&_cv);
#endif
		if (!_ring) _threadOk = false;
	}
	void destroy() {
		if (_listed) {
			MUSIC_LIST_LOCK();
			for (Mp3Prefetch **pp = &g_musicList; *pp; pp = &(*pp)->_listNext)
				if (*pp == this) { *pp = _listNext; break; }
			MUSIC_LIST_UNLOCK();
		}
		if (_owns) delete _in;
		free(_ring);
		free(_chunk);
#ifdef _arch_dreamcast
		cond_destroy(&_cv);
		mutex_destroy(&_m);
#endif
		delete this;
	}
	// sans fil (creation impossible) : lecture directe, comme avant
	int directRead(byte *dst, int n, bool *eof) {
		if (_seekPending) { _in->seek(_seekPos); _seekPending = false; }
		const int r = (int)_in->read(dst, n);
		*eof = r < n || _in->eos();
		return r;
	}

	static void *threadMain(void *arg) {
		Mp3Prefetch *p = (Mp3Prefetch *)arg;
		byte *chunk = p->_chunk; // pris avec l'anneau (constructeur) : ne peut plus manquer ici
		for (;;) {
			p->lock();
			while (!p->_stop && !p->_seekPending && (p->_eof || !p->_ring || kRing - p->_count < kChunk))
				p->waitSignal(100);
			if (p->_stop) break;
			int64 seekTo = -1;
			if (p->_seekPending) { seekTo = p->_seekPos; p->_seekPending = false; }
			const uint32 gen = p->_gen;
			p->unlock();
			// disque hors verrou : le decodeur continue de puiser dans l'anneau
			if (seekTo >= 0) p->_in->seek(seekTo);
			const int r = (int)p->_in->read(chunk, kChunk);
			const bool eof = r < kChunk || p->_in->eos();
			p->lock();
			if (gen == p->_gen && !p->_seekPending && p->_ring) {
				for (int i = 0; i < r;) {
					int c = r - i;
					if (c > kRing - p->_head) c = kRing - p->_head;
					memcpy(p->_ring + p->_head, chunk + i, c);
					p->_head = (p->_head + c) % kRing;
					p->_count += c;
					i += c;
				}
				if (eof) p->_eof = true;
				p->signal();
			}
			p->unlock();
		}
		// sortie (verrou tenu)
		const bool last = --p->_refs == 0;
		p->unlock();
		if (last) p->destroy();
		return nullptr;
	}
};

class DcMp3Stream : public Audio::SeekableAudioStream {
public:
	DcMp3Stream(Common::SeekableReadStream *in, DisposeAfterUse::Flag dispose)
		: _base(in->pos()), _size(in->size()) {
		_pf = Mp3Prefetch::start(in, dispose == DisposeAfterUse::YES, _base);
		restartAt(0);
		if (decodeFrame()) {
			_rate = _info.hz;
			_channels = _info.channels;
			// longueur estimee (debit constant) : taille / octets par trame x echantillons par trame
			const int spf = _pcmN / _channels;
			if (_info.frame_bytes > 0)
				_lengthFrames = (uint64)(_size - _base) / _info.frame_bytes * spf;
			warning("MP3 : %d Hz, %d voie(s), %d kbit/s, %d echantillons par trame", _rate, _channels, _info.bitrate_kbps, spf);
		} else {
			_eos = true;
			warning("MP3 : aucune trame lisible");
		}
	}
	~DcMp3Stream() override {
		_pf->release();
		free(_cache);
	}

	int readBuffer(int16 *buffer, const int numSamples) override {
		int done = 0;
		while (done < numSamples) {
			if (_pcmPos >= _pcmN) {
				if (_eos || !decodeFrame()) { _eos = true; break; }
				continue;
			}
			int n = _pcmN - _pcmPos;
			if (n > numSamples - done) n = numSamples - done;
			memcpy(buffer + done, _pcm + _pcmPos, n * 2);
			_pcmPos += n; done += n;
		}
		return done;
	}
	bool isStereo() const override { return _channels == 2; }
	int getRate() const override { return _rate; }
	bool endOfData() const override { return _eos && _pcmPos >= _pcmN; }
	Audio::Timestamp getLength() const override { return Audio::Timestamp(0, (uint32)_lengthFrames, _rate); }

	bool seek(const Audio::Timestamp &where) override {
		if (_rate <= 0) return false;
		const uint32 target = (uint32)where.convertToFramerate(_rate).totalNumberOfFrames(); // trames audio (G+D)
		// derniere trame indexee qui commence avant la cible (recherche dichotomique) ; au-dela de l'index : depuis la
		// position courante si elle est avant la cible
		uint32 k = 0;
		if (!_index.empty()) {
			uint32 lo = 0, hi = _index.size() - 1;
			while (lo < hi) { const uint32 mid = (lo + hi + 1) / 2; if (_index[mid].pos <= target) lo = mid; else hi = mid - 1; }
			k = lo;
		}
		const bool ahead = _frameNo > k && _outPos <= target && !(_pcmN && _curFramePos > target);
		if (!ahead) {
			// 3 trames completes avant la cible (recouvrement MDCT et etat du banc de synthese), et pour la premiere
			// d'entre elles les 511 octets precedents (reservoir de bits maximal)
			uint32 from = k >= 3 ? k - 3 : 0;
			if (from < _index.size()) {
				const uint32 need = _index[from].off;
				while (from > 0 && need - _index[from].off < 512) from--;
			} else
				from = 0;
			restartAt(from);
		}
		_seeking = true;
		for (;;) {
			if (!decodeFrame()) { _seeking = false; _eos = true; _pcmN = _pcmPos = 0; return false; }
			if (_curFramePos + (uint32)(_pcmN / _channels) > target) break;
		}
		_seeking = false;
		const uint32 skip = (target > _curFramePos ? target - _curFramePos : 0) * _channels;
		_pcmPos = skip < (uint32)_pcmN ? (int)skip : _pcmN;
		return true;
	}

private:
	enum { kBuf = 16384, kMinAvail = 2048 };
	Mp3Prefetch *_pf;
	int64 _base, _size;
	bool _fileEof = false;             // fin du fichier atteinte (plus rien a lire)
	uint32 _starved = 0, _waitLoops = 0;
	bool _seeking = false;
	mp3dec_t _dec;
	mp3dec_frame_info_t _info;
	byte _buf[kBuf];
	int _bufPos = 0, _bufLen = 0;
	int64 _bufFileOff = 0;            // position fichier de _buf[0]
	int16 _pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
	int _pcmN = 0, _pcmPos = 0;
	int _rate = 22050, _channels = 2, _spf = 0;
	uint64 _lengthFrames = 0;
	bool _eos = false;
	uint32 _frameNo = 0;               // numero de la prochaine trame decodee
	uint32 _outPos = 0;                // position (trames audio) du debut de la prochaine trame
	uint32 _curFramePos = 0;           // position du debut de la trame dans _pcm
	struct Idx { uint32 off, pos; };   // decalage (depuis _base) et position audio de chaque trame deja vue
	Common::Array<Idx> _index;

	// Cache de recherche : les 64 Ko lus apres le dernier point de recherche passe par le disque. La boucle d'une
	// musique revient toujours au meme point (debut ou point de boucle) : la deuxieme fois et les suivantes, le
	// decodeur repart du cache sans attendre le disque (dans le fil audio, sous le verrou du mixeur), pendant que le
	// fil de lecture reprend juste apres la fin du cache.
	enum { kCache = 64 * 1024 };
	// servi seulement s'il reste au moins 1,5 s de musique apres le point (le temps que le fil de lecture reprenne)
	int cacheAhead() const {
		int b = _kbps > 0 ? _kbps * 1000 / 8 * 3 / 2 : 24 * 1024;
		if (b < 4096) b = 4096;
		if (b > kCache / 2) b = kCache / 2;
		return b;
	}
	int _kbps = 0;
	byte *_cache = nullptr;
	int64 _cacheOff = 0;               // position fichier de _cache[0]
	int _cacheLen = 0;
	bool _cacheEof = false;            // le cache va jusqu'a la fin du fichier
	bool _capturing = false, _serving = false;
	// Point de boucle annonce (dcMp3SetLoopHint) : la lecture normale commence a remplir le cache un peu avant
	// lui, pour que meme le premier retour en boucle parte du cache.
	int64 _hint = -1;                  // en trames audio
	bool _hintDone = false;

public:
	void setLoopHint(int64 frames) { _hint = frames; _hintDone = false; }
private:

	void restartAt(uint32 frameNo) {
		mp3dec_init(&_dec);
		_frameNo = frameNo;
		const uint32 off = frameNo < _index.size() ? _index[frameNo].off : 0;
		_outPos = frameNo < _index.size() ? _index[frameNo].pos : 0;
		_bufPos = _bufLen = 0;
		_bufFileOff = _base + off;
		_fileEof = false;
		_pcmN = _pcmPos = 0;
		_eos = false;
		if (_cache && _cacheLen > 0 && _bufFileOff >= _cacheOff &&
		    (_bufFileOff + cacheAhead() <= _cacheOff + _cacheLen || (_cacheEof && _bufFileOff < _cacheOff + _cacheLen))) {
			_serving = true; // depuis le cache ; le fil de lecture reprend apres
			_capturing = _cacheLen < kCache && !_cacheEof; // et le cache continue de grossir avec la suite
			_pf->seek(_cacheOff + _cacheLen); // en fin de fichier, le fil rendra aussitot la fin
			return;
		}
		_serving = false;
		_pf->seek(_bufFileOff);
		if (!_cache) _cache = (byte *)malloc(kCache);
		_capturing = _cache != nullptr;
		_cacheOff = _bufFileOff;
		_cacheLen = 0;
		_cacheEof = false;
	}
	void refill() {
		if (_bufPos > 0) {
			memmove(_buf, _buf + _bufPos, _bufLen - _bufPos);
			_bufFileOff += _bufPos;
			_bufLen -= _bufPos;
			_bufPos = 0;
		}
		if (_bufLen < kBuf && !_fileEof) {
			const int64 at = _bufFileOff + _bufLen; // position fichier des octets a ajouter
			int want = kBuf - _bufLen;
			if (_serving) {
				if (at >= _cacheOff && at < _cacheOff + _cacheLen) {
					int c = (int)(_cacheOff + _cacheLen - at);
					if (c > want) c = want;
					memcpy(_buf + _bufLen, _cache + (at - _cacheOff), c);
					_bufLen += c;
					if (at + c >= _cacheOff + _cacheLen) {
						_serving = false; // la suite vient du fil de lecture
						if (_cacheEof) _fileEof = true;
					}
					return;
				}
				_serving = false;
			}
			// attente seulement au demarrage et pendant une recherche ; en lecture normale, un anneau vide donne
			// une trame de silence tout de suite (le fil audio ne doit pas attendre le disque)
			bool eof = false;
			const int got = _pf->read(_buf + _bufLen, want, (_spf && !_seeking) ? 0 : 40, &eof);
			if (_capturing) {
				if (at == _cacheOff + _cacheLen) {
					int c = got;
					if (c > kCache - _cacheLen) c = kCache - _cacheLen;
					memcpy(_cache + _cacheLen, _buf + _bufLen, c);
					_cacheLen += c;
					if (eof && c == got) _cacheEof = true;
					if (_cacheLen >= kCache || _cacheEof) _capturing = false;
				} else
					_capturing = false;
			}
			_bufLen += got;
			if (eof) _fileEof = true;
		}
	}
	// decode une trame dans _pcm ; faux en fin de fichier
	bool decodeFrame() {
		for (;;) {
			if (_bufLen - _bufPos < kMinAvail) refill();
			const int avail = _bufLen - _bufPos;
			if (avail <= 0 && _fileEof) return false;
			if (!_fileEof && avail < kMinAvail) {
				// anneau vide (disque trop lent) : une trame de silence plutot que la fin de la musique
				// au demarrage et pendant une recherche : on attend les donnees (jusqu'a ~10 s), pas de silence
				if (!_spf || _seeking) { if (++_waitLoops > 250) return false; continue; }
				if (_starved++ < 20 || (_starved & 63) == 0) warning("MP3 : lecture en retard, silence (%u)", _starved);
				_pcmN = _spf * _channels;
				memset(_pcm, 0, _pcmN * 2);
				_pcmPos = 0;
				return true;
			}
			_waitLoops = 0;
			_info.hz = 0; // remis a 0 : non nul apres l'appel si une trame a ete trouvee
			const int n = mp3dec_decode_frame(&_dec, _buf + _bufPos, avail, _pcm, &_info);
			if (_info.frame_bytes <= 0) {
				// rien de decodable dans ce qui reste
				if (_fileEof) return false;
				_bufPos = _bufLen; // tampon plein sans trame : on saute
				continue;
			}
			const uint32 frameOff = (uint32)(_bufFileOff + _bufPos + _info.frame_offset - _base);
			_bufPos += _info.frame_bytes;
			if (_info.hz <= 0) continue; // octets sautes (pas de trame : ID3, donnees parasites)
			// une trame : comptee meme sans echantillons (reservoir de bits incomplet apres une recherche). Sa position
			// vient de l'index si elle y est deja (une trame muette apres recherche ne decale pas la suite).
			const uint32 fpos = _frameNo < _index.size() ? _index[_frameNo].pos : _outPos;
			if (_frameNo == _index.size()) { Idx e = { frameOff, fpos }; _index.push_back(e); }
			if (_hint >= 0 && !_hintDone && n > 0 && _cache) {
				// un quart de seconde avant le point de boucle : le cache repart de cette trame (deja dans _buf)
				const int64 margin = _rate / 4;
				const int64 startAt = _hint > margin ? _hint - margin : 0;
				if ((int64)fpos >= startAt && (int64)fpos <= _hint) {
					const int64 abs = _base + frameOff;
					const int64 have = _bufFileOff + _bufLen;
					if (abs >= _cacheOff && abs < _cacheOff + _cacheLen) {
						// deja dans le cache (eventuellement en train d'etre servi) : on garde la partie a partir d'ici
						const int keep = (int)(_cacheOff + _cacheLen - abs);
						memmove(_cache, _cache + (abs - _cacheOff), keep);
						_cacheOff = abs;
						_cacheLen = keep;
						_capturing = _cacheLen < kCache && !_cacheEof;
					} else if (!_serving && abs >= _bufFileOff && abs < have) {
						int c = (int)(have - abs);
						if (c > kCache) c = kCache;
						memcpy(_cache, _buf + (abs - _bufFileOff), c);
						_cacheOff = abs;
						_cacheLen = c;
						_cacheEof = _fileEof && c == (int)(have - abs);
						_capturing = _cacheLen < kCache && !_cacheEof;
					}
					_hintDone = true;
				} else if ((int64)fpos > _hint)
					_hintDone = true; // deja passe (lecture commencee apres le point de boucle)
			}
			_frameNo++;
			_outPos = _frameNo < _index.size() ? _index[_frameNo].pos : fpos + (n > 0 ? (uint32)n : 0);
			if (n <= 0) continue;
			_curFramePos = fpos;
			_kbps = _info.bitrate_kbps;
			_spf = n;
			_pcmN = n * _info.channels;
			_pcmPos = 0;
			return true;
		}
	}
};

// ---- Musique convertie (tools/emi_music.c) : ADPCM IMA 22 050 Hz par blocs de 1024 trames ----
// Decodage de quelques operations par echantillon (le MP3 44,1 kHz stereo prenait 15 a 30 % du processeur). Chaque
// bloc porte l'etat initial du decodeur : recherche exacte en sautant au bloc. Lecture par le meme fil anticipe que le
// MP3 ; les blocs du point de boucle sont gardes en memoire au premier passage (retour en boucle sans disque).
static const int kImaStep[89] = {7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60,
	66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598,
	658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026,
	4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350,
	22385, 24623, 27086, 29794, 32767};
static const int kImaIdx[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

class DcImaStream : public Audio::SeekableAudioStream {
public:
	enum { kFrames = 1024, kBlockCh = 4 + 512, kCacheBlocks = 48 }; // 48 blocs = 2,2 s a 22 kHz (~50 Ko en stereo)
	DcImaStream(Common::SeekableReadStream *in, DisposeAfterUse::Flag dispose) {
		const int64 at = in->pos();
		byte h[32];
		in->read(h, 32);
		_ch = h[6] ? h[6] : 1;
		_rate = (int)READ_LE_UINT32(h + 8);
		_total = READ_LE_UINT32(h + 16);
		_data = at + 32;
		_blkBytes = _ch * kBlockCh;
		_nblk = (_total + kFrames - 1) / kFrames;
		_blk = (byte *)malloc(_blkBytes);
		_pcm = (int16 *)malloc(kFrames * _ch * sizeof(int16));
		_pf = Mp3Prefetch::start(in, dispose == DisposeAfterUse::YES, _data);
		_pf->registerMusic();
		_ringBlock = 0;
		warning("MUSIQUE : ADPCM %d Hz, %d voie(s), %.1f s", _rate, _ch, (double)_total / (_rate ? _rate : 1));
	}
	~DcImaStream() override {
		_pf->release();
		free(_blk);
		free(_pcm);
		free(_cache);
	}
	int readBuffer(int16 *buffer, const int numSamples) override {
		// video en fond (dcMusicSuspend) : silence sans avancer ; a la reprise, anneau repris et relu depuis le bloc
		// attendu (le contenu de l'anneau a ete perdu)
		if (g_musicSuspended) {
			_suspended = true;
			memset(buffer, 0, numSamples * sizeof(int16));
			return numSamples;
		}
		if (_suspended) {
			if (!_pf->restoreRing()) {
				memset(buffer, 0, numSamples * sizeof(int16));
				return numSamples;
			}
			_suspended = false;
			_blkGot = 0;
			_ringBlock = _next;
			_pf->seek(_data + (int64)_next * _blkBytes);
		}
		int done = 0;
		while (done < numSamples) {
			if (_pcmPos >= _pcmN) {
				if (_next >= _nblk) { _eos = true; break; }
				const int r = decodeBlock(_next, false);
				if (r == kNotReady) break; // disque pas encore la : rien de perdu, la suite au prochain appel
				if (r == kEof) { _eos = true; break; }
				continue;
			}
			int n = _pcmN - _pcmPos;
			if (n > numSamples - done) n = numSamples - done;
			memcpy(buffer + done, _pcm + _pcmPos, n * 2);
			_pcmPos += n;
			done += n;
		}
		return done;
	}
	bool isStereo() const override { return _ch == 2; }
	int getRate() const override { return _rate; }
	bool endOfData() const override { return _eos || (_next >= _nblk && _pcmPos >= _pcmN); }
	Audio::Timestamp getLength() const override { return Audio::Timestamp(0, _total, _rate); }
	// Recherche sans attente (EMI-DC) : appelee par le fil du jeu a chaque changement de musique (changement de plan).
	// Elle ne fait que repositionner la lecture anticipee ; le premier bloc est decode par le fil son quand les octets
	// sont arrives (avant : attente du disque dans le fil du jeu).
	bool seek(const Audio::Timestamp &where) override {
		uint32 f = (uint32)where.convertToFramerate(_rate).totalNumberOfFrames();
		if (f > _total) f = _total;
		const uint32 b = f / kFrames;
		warning("MUSIQUE : recherche a %.2f s sur %.1f s", (double)f / (_rate ? _rate : 1), (double)_total / (_rate ? _rate : 1));
		_pcmN = _pcmPos = 0;
		_blkGot = 0;
		if (b >= _nblk) { _eos = true; _next = _nblk; return f >= _total; }
		_eos = false;
		_next = b;
		_skip = (int)((f - b * kFrames) * _ch); // echantillons a sauter dans le premier bloc decode
		const bool cached = _cache && _cacheN && b >= _cacheFirst && b < _cacheFirst + _cacheN;
		if (!cached && b != _ringBlock) {
			_ringBlock = b;
			_pf->seek(_data + (int64)b * _blkBytes);
		}
		return true;
	}
	void setLoopHint(int64 frames) {
		if (frames < 0) return;
		_hintBlock = (uint32)(frames / kFrames);
		if (!_cache) _cache = (byte *)malloc(kCacheBlocks * _blkBytes);
	}

private:
	Mp3Prefetch *_pf;
	bool _suspended = false;
	int _ch = 1, _rate = 22050, _blkBytes = 0;
	uint32 _total = 0, _nblk = 0;
	int64 _data = 0;
	byte *_blk;
	int16 *_pcm;
	int _pcmN = 0, _pcmPos = 0;
	uint32 _next = 0;      // prochain bloc a decoder
	uint32 _ringBlock;     // bloc que le fil de lecture livrera ensuite
	bool _eos = false;
	int _blkGot = 0;   // octets du bloc courant deja recus (lecture non bloquante)
	int _skip = 0;     // echantillons a sauter apres une recherche
	enum { kOk, kNotReady, kEof };
	uint32 _starved = 0;
	// blocs gardes en memoire autour du point de boucle
	byte *_cache = nullptr;
	int64 _hintBlock = -1;
	uint32 _cacheFirst = 0, _cacheN = 0;

	// octets d'un bloc : cache, sinon anneau du fil de lecture. Jamais d'attente (fil son) sauf mayWait (amorce).
	int fetch(uint32 b, bool mayWait) {
		if (_cache && _cacheN && b >= _cacheFirst && b < _cacheFirst + _cacheN) {
			memcpy(_blk, _cache + (b - _cacheFirst) * _blkBytes, _blkBytes);
			_blkGot = 0;
			// le fil de lecture prepare deja la suite du cache
			if (_ringBlock != _cacheFirst + _cacheN) {
				_ringBlock = _cacheFirst + _cacheN;
				_pf->seek(_data + (int64)_ringBlock * _blkBytes);
			}
			return kOk;
		}
		if (b != _ringBlock) {
			_ringBlock = b;
			_blkGot = 0;
			_pf->seek(_data + (int64)b * _blkBytes);
		}
		bool eof = false;
		int waits = 0;
		while (_blkGot < _blkBytes) {
			const int r = _pf->read(_blk + _blkGot, _blkBytes - _blkGot, mayWait ? 40 : 0, &eof);
			_blkGot += r;
			if (_blkGot >= _blkBytes) break;
			if (eof) { _blkGot = 0; return kEof; }
			if (!mayWait || ++waits > 50) {
				if (r == 0 && (_starved++ < 20 || (_starved & 63) == 0))
					warning("MUSIQUE : bloc %u pas encore lu, attente (%u)", (unsigned)b, (unsigned)_starved);
#ifdef _arch_dreamcast
				// 13/12 (jeu fige apres une victoire au Monkey Kombat : lecture de la musique arretee, fil du jeu bloque
				// dans fs_iso9660) : liste des fils et de leurs appelants au journal, une fois, sans attendre L + R + Y
				if (_starved == 512) dc_thread_dump("musique sans donnees depuis 512 tours");
#endif
				return kNotReady; // octets deja recus gardes (_blkGot) : on reprend au meme endroit
			}
		}
		_blkGot = 0;
		_ringBlock = b + 1;
		// premier passage sur le point de boucle : copie de ce bloc et des suivants
		if (_cache && _hintBlock >= 0 && _cacheN < kCacheBlocks) {
			if (_cacheN == 0 && (int64)b == _hintBlock)
				_cacheFirst = b;
			if ((int64)_cacheFirst == _hintBlock && b == _cacheFirst + _cacheN) {
				memcpy(_cache + _cacheN * _blkBytes, _blk, _blkBytes);
				_cacheN++;
			}
		}
		return kOk;
	}
	int decodeBlock(uint32 b, bool mayWait) {
		const int fr = fetch(b, mayWait);
		if (fr != kOk) return fr;
		const uint32 nf = (b + 1) * kFrames <= _total ? (uint32)kFrames : _total - b * kFrames;
		for (int c = 0; c < _ch; c++) {
			const byte *p = _blk + c * kBlockCh;
			int pred = (int16)READ_LE_UINT16(p);
			int idx = p[2] > 88 ? 88 : p[2];
			int16 *o = _pcm + c;
			o[0] = (int16)pred;
			for (uint32 k = 1; k < nf; k++) {
				const int nib = (p[4 + (k - 1) / 2] >> (((k - 1) & 1) * 4)) & 15;
				const int step = kImaStep[idx];
				int d = step >> 3;
				if (nib & 1) d += step >> 2;
				if (nib & 2) d += step >> 1;
				if (nib & 4) d += step;
				pred = (nib & 8) ? pred - d : pred + d;
				if (pred > 32767) pred = 32767;
				if (pred < -32768) pred = -32768;
				idx += kImaIdx[nib & 7];
				if (idx < 0) idx = 0;
				if (idx > 88) idx = 88;
				o[k * _ch] = (int16)pred;
			}
		}
		_pcmN = (int)(nf * _ch);
		_pcmPos = _skip < _pcmN ? _skip : _pcmN;
		_skip = 0;
		_next = b + 1;
		return kOk;
	}
};

} // namespace

// dc_mpeg.cpp : video en fond (la musique du jeu est a volume 0) ; rend les octets liberes
size_t dcMusicSuspend(bool on) {
	g_musicSuspended = on;
	return on ? Mp3Prefetch::dropAllMusicRings() : 0;
}

void dcMp3SetLoopHint(Audio::SeekableAudioStream *s, const Audio::Timestamp &loopStart) {
	DcMp3Stream *m = dynamic_cast<DcMp3Stream *>(s);
	if (m && m->getRate() > 0)
		m->setLoopHint((int64)loopStart.convertToFramerate(m->getRate()).totalNumberOfFrames());
	DcImaStream *ima = dynamic_cast<DcImaStream *>(s);
	if (ima && ima->getRate() > 0)
		ima->setLoopHint((int64)loopStart.convertToFramerate(ima->getRate()).totalNumberOfFrames());
}

Audio::SeekableAudioStream *dcMakeMP3Stream(Common::SeekableReadStream *in, DisposeAfterUse::Flag dispose) {
	if (!in) return nullptr;
	// musique convertie par tools/emi_music.c : "DCIM" juste apres l'en-tete RIFF
	const int64 at = in->pos();
	byte tag[4] = {0, 0, 0, 0};
	in->read(tag, 4);
	in->seek(at);
	if (!memcmp(tag, "DCIM", 4))
		return new DcImaStream(in, dispose);
	return new DcMp3Stream(in, dispose);
}
