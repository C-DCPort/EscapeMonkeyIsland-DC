// Sauvegardes ScummVM sur VMU (premiere carte memoire trouvee, quel que soit le port).
// - un fichier VMU par fichier ScummVM (nom tel quel, 12 caracteres au plus : efmi001.gsv, efmi.cfg) ;
// - entete VMU (vmu_pkg) fabriquee ici ; lu et ecrit en O_META (fichier brut, entete comprise) ;
// - parties compressees en LZMA a la fin (donnee brute gardee en RAM, ~130 Ko ; repli gzip niveau 9) ;
//   le fichier n'est ecrit qu'a finalize() / a la destruction, apres verification de la place libre.
// - la liste des fichiers du VMU est gardee en memoire (les acces Maple sont lents) et relue apres une ecriture.
#include "common/savefile.h"
#include "common/memstream.h"
#include "common/compression/deflate.h"
#include "common/str.h"
#include "common/str-array.h"
#include "common/array.h"
#include "common/util.h"
#include "common/endian.h"
#include "common/file.h"
#include <kos.h>
#include <dc/vmu_pkg.h>
#include <dc/vmufs.h>
#include <zlib.h>
#include "dc_lzma.h"
// memoire son (dc_backend.cpp)
uint32 emiAramAlloc(uint32 bytes);
void emiAramWrite(uint32 dst, const void *src, uint32 bytes);
void emiAramRead(uint32 src, void *dst, uint32 bytes);
void emiAramFree(uint32 a);
uint32 emiAramAvail();
#include "dc_savemem.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <malloc.h>
#include <sys/stat.h>

size_t emiHeapFreeBytes(); // stubs.cpp
bool dc_log_save_sd();      // dc_console.cpp : journal sur la carte SD si montee
void dc_log_sync(bool on);  // dc_console.cpp : journal envoye ligne a ligne pendant une sauvegarde
void dc_log_sync_load(bool on); // dc_console.cpp : meme chose pour un chargement (emi_chargement.txt)

// Resultat de la derniere partie ecrite (hors reglages .cfg) : savegameSave (grim.cpp, patch savemsg) le passe au
// Lua (dc_save_failed), et dc_menu.lua remplace alors "Partie sauvegardee" par le message d'echec du jeu.
bool g_dcLastSaveFailed = false;
// 03/12 soir (patch savefull) : derniere partie refusee faute de place sur le VMU -> grim.cpp pose dc_save_full, et
// dc_menu.lua affiche "carte memoire pleine, supprimez une partie" au lieu du simple message d'echec
bool g_dcLastSaveFull = false;
static bool s_dcSaveFull = false;
// Taille fixe d'une partie sur le VMU, en blocs de 512 octets (annoncee au joueur par l'ecran du demarrage)
// 02/12 : 48 (choix du joueur ; parties de 39 a 46 blocs reels) ; puis 40 avec savedict2 et la fenetre de 64 Ko
// (mesure sur PC sans la partie testee dans le dictionnaire : 24 a 29 blocs ; Lucre/luc pas encore mesuree)
// 02/12 soir : 36 avec le format LUAS v18 (patch luasnap5) et savedict3 : 21 a 29 blocs reels (validation croisee sur
// les 4 parties du VMU, Lucre/luc 29), 7 blocs de marge pour la suite du jeu
// 03/12 soir : 48. Les parties grossissent avec l'avancee du jeu (logs 027-028, Lucre puis marais : 75 a 78 Ko bruts,
// 21 a 23 Ko compresses, 44 a 47 blocs) : avec 36, une partie depassait sa place et ne pouvait plus remplacer
// l'ancienne quand la carte etait pleine (44 blocs pour 42 libres, 4 parties). 4 parties de 48 + efmi.cfg tiennent
// sur un VMU vide (200 blocs).
static const int kDcSaveBlocks = 48;
// Dictionnaire predefini des parties (savedict1.bin a la racine des donnees du disque, fait par tools/emi_savedict.py
// a partir de vraies parties) : une partie compressee avec lui le designe par ce numero. Un dictionnaire publie ne
// change plus jamais ; un nouveau prend le numero suivant (l'ancien reste sur le disque pour relire les parties).
// 02/12 : savedict2.bin (64 Ko, fin des parties efmi000, 002, 003 au format LUAS v17, tools/emi_savedict.py avec
// DICT_SIZE=65535), utilise avec la fenetre de 64 Ko de dc_lzma.c : -25 a -40 % (mesure sans la partie testee)
// 02/12 soir : savedict3.bin (63488 octets, secteurs entiers), fin des parties efmi003, 002, 000 et 001 du VMU
// converties au format LUAS v18 (tools/emi_luas18.py, memes octets que le jeu) : le format v18 range les valeurs en
// flux separes, que savedict2 (v17) ne connait pas. savedict2 reste sur le disque pour les parties deja ecrites.
static const int kDcSaveDictId = 3;
// 01/12 : reserve de la sauvegarde d'abord (dc_savemem.h, d'un seul tenant), tas ensuite ; free() rend a la bonne place
static void *dcSaveMem(size_t n) {
	void *p = dc_save_alloc(n);
	return p ? p : malloc(n);
}
static void dcSaveArenaLog(const char *what) {
	size_t sz = 0, used = 0, peak = 0, big = 0;
	unsigned fails = 0;
	dc_save_arena_stats(&sz, &used, &peak, &big, &fails);
	fprintf(stderr, "VMU : reserve de la sauvegarde (%s) : %u Ko au plus sur %u, %u Ko pris, %u refus depuis le demarrage\n",
		what, (unsigned)(peak / 1024), (unsigned)(sz / 1024), (unsigned)(used / 1024), fails);
	dc_save_arena_reset_peak();
}

// Dictionnaire numero id lu sur le disque (malloc, a liberer) ; nullptr s'il manque
static uint8_t *dcLoadSaveDict(int id, size_t *n) {
	*n = 0;
	Common::File f;
	if (!f.open(Common::Path(Common::String::format("savedict%d.bin", id))))
		return nullptr;
	const int64 sz = f.size();
	if (sz <= 0 || sz > 0xffff)
		return nullptr;
	uint8_t *b = (uint8_t *)dcSaveMem((size_t)sz);
	if (!b)
		return nullptr;
	if (f.read(b, (uint32)sz) != (uint32)sz) {
		free(b);
		return nullptr;
	}
	*n = (size_t)sz;
	return b;
}

namespace {

struct VmuEntry { Common::String name; uint32 size; };

maple_device_t *g_vmuDev = nullptr;
char g_vmuDir[16] = "";
Common::Array<VmuEntry> g_vmuList;
bool g_vmuListOk = false;

// Premiere carte memoire presente (A1, A2, B1...) ; si elle change, la liste est relue.
// derniere partie lue (voir openRawFile) ; videe a chaque ecriture ou suppression
byte *g_cache = nullptr;
int g_cacheLen = 0;
bool g_cacheOk = false;
Common::String g_cacheName;
maple_device_t *g_cacheDev = nullptr;
void cacheDrop() { free(g_cache); g_cache = nullptr; g_cacheLen = 0; g_cacheOk = false; }
void cacheStore(const Common::String &vname, const byte *data, int len) {
	cacheDrop();
	g_cache = (byte *)malloc(len);
	if (!g_cache) return;
	memcpy(g_cache, data, len);
	g_cacheLen = len; g_cacheName = vname; g_cacheDev = g_vmuDev; g_cacheOk = true;
}

bool vmuFind() {
	maple_device_t *d = maple_enum_type(0, MAPLE_FUNC_MEMCARD);
	if (!d) {
		if (g_vmuDev) fputs("VMU : plus de carte memoire\n", stderr);
		g_vmuDev = nullptr; g_vmuListOk = false;
		return false;
	}
	if (d != g_vmuDev) {
		g_vmuDev = d;
		snprintf(g_vmuDir, sizeof g_vmuDir, "/vmu/%c%d", 'a' + d->port, d->unit);
		g_vmuListOk = false;
		fprintf(stderr, "VMU : sauvegardes sur %s (%d blocs libres)\n", g_vmuDir, vmufs_free_blocks(d));
	}
	return true;
}

void vmuReadList() {
	g_vmuList.clear();
	g_vmuListOk = true;
	file_t h = fs_open(g_vmuDir, O_RDONLY | O_DIR);
	if (h == FILEHND_INVALID) return;
	const dirent_t *e; // fs_readdir renvoie un pointeur const (KOS 2.x)
	while ((e = fs_readdir(h)) != nullptr) {
		VmuEntry v; v.name = e->name; v.size = e->size < 0 ? 0 : (uint32)e->size;
		g_vmuList.push_back(v);
	}
	fs_close(h);
}

// Nom VMU : 12 caracteres au plus (au-dela : tronque, en gardant l'extension si possible)
Common::String vmuName(const Common::String &name) {
	if (name.size() <= 12) return name;
	const char *dot = strrchr(name.c_str(), '.');
	if (dot && strlen(dot) <= 4) return Common::String(name.c_str(), 12 - strlen(dot)) + dot;
	return Common::String(name.c_str(), 12);
}

const VmuEntry *vmuLookup(const Common::String &vname) {
	if (!g_vmuListOk) vmuReadList();
	for (uint i = 0; i < g_vmuList.size(); i++)
		if (g_vmuList[i].name.equalsIgnoreCase(vname)) return &g_vmuList[i];
	return nullptr;
}

uint8_t *vmuRawRead(const char *path, ssize_t *n) {
	file_t f = fs_open(path, O_RDONLY | O_META);
	if (f == FILEHND_INVALID) return nullptr;
	const ssize_t total = fs_total(f);
	if (total <= 0 || total > 200 * 512) { fs_close(f); return nullptr; }
	uint8_t *buf = (uint8_t *)malloc(total);
	const ssize_t r = buf ? fs_read(f, buf, total) : -1;
	fs_close(f);
	if (r != total) { free(buf); return nullptr; }
	*n = total;
	return buf;
}

// Icone 32x32 a 16 couleurs (4 bits par pixel) : cadre et diagonale, rien de reconnaissable
void vmuIcon(uint8_t *icon) {
	for (int y = 0; y < 32; y++)
		for (int x = 0; x < 32; x += 2) {
			int c[2];
			for (int k = 0; k < 2; k++) {
				const int xx = x + k;
				const bool edge = y < 2 || y >= 30 || xx < 2 || xx >= 30;
				const bool wave = (y >= 18 && y < 22 && ((xx + y) & 4));
				c[k] = edge ? 1 : wave ? 3 : 2;
			}
			icon[y * 16 + x / 2] = (uint8_t)((c[0] << 4) | c[1]);
		}
}

// Parties : donnee brute gardee en RAM (~130 Ko, par morceaux de 8 Ko pris dans le tas, puis dans la reserve de la
// sauvegarde s'il le faut) puis compressee d'un coup en LZMA a la fin (~18 % de moins que gzip niveau 9). Le codeur
// (~370 Ko) est pris dans la reserve de la sauvegarde (dc_savemem.h) ; s'il manque, repli sur gzip niveau 9.
class VmuOut : public Common::WriteStream {
public:
	VmuOut(const Common::String &name, bool compress) : _name(name), _compress(compress) {
		_sync = !_name.hasSuffixIgnoreCase(".cfg");
		if (_sync) dc_log_sync(true); // journal en direct jusqu'a la fin de l'ecriture (redemarrage sans trace, 02/12)
	}
	~VmuOut() override {
		finalize();
		free(_packed);
		freeChunks();
		if (_sync) dc_log_sync(false);
	}

	uint32 write(const void *data, uint32 n) override {
		if (_failed || _done) return 0;
		const byte *b = (const byte *)data;
		uint32 done = 0;
		while (done < n) {
			if (_chunks.empty() || _lens.back() == kChunk) {
				byte *c = nullptr;
				// 02/12 : morceau plein -> memoire son (ARAM) ; son tampon en RAM sert au morceau suivant. La partie
				// brute (60 a 80 Ko) ne pese plus sur le tas pendant l'ecriture de l'etat Lua et la compression.
				if (!_chunks.empty() && _chunks.back() && !_noAram) {
					// marge de 256 Ko laissee au son (anneaux des voix et bruitages lances pendant la sauvegarde)
					// 03/12 nuit : plus d'appel a snd_mem_available (console figee a la sauvegarde) : le morceau est pris,
					// puis une seule prise d'essai de 256 Ko verifie la marge (rendue aussitot ; si elle echoue, le
					// morceau est rendu aussi et la suite reste en RAM : un seul message de KOS par sauvegarde)
					uint32 a = emiAramAlloc(kChunk);
					if (a) {
						const uint32 m = emiAramAlloc(256 * 1024);
						if (m) emiAramFree(m);
						else { emiAramFree(a); a = 0; }
					}
					if (a) {
						emiAramWrite(a, _chunks.back(), kChunk);
						c = _chunks.back();
						_chunks.back() = nullptr;
						_aram.back() = a;
						_nAram++;
					} else {
						_noAram = true; // memoire son pleine : la suite reste en RAM
					}
				}
				if (!c) c = (byte *)malloc(kChunk);
				if (!c) c = (byte *)dc_save_alloc(kChunk);
				if (!c) {
					fprintf(stderr, "VMU : %s : morceau de 8 Ko refuse (%u octets ecrits)\n", _name.c_str(), (unsigned)_raw);
					_failed = true;
					return done;
				}
				_chunks.push_back(c);
				_lens.push_back(0);
				_aram.push_back(0);
			}
			const uint32 k = MIN<uint32>(kChunk - (uint32)_lens.back(), n - done);
			memcpy(_chunks.back() + _lens.back(), b + done, k);
			_lens.back() += k;
			done += k;
			_raw += k;
		}
		return n;
	}
	bool err() const override { return _failed; }
	void clearErr() override { _failed = false; }
	int64 pos() const override { return _raw; }
	bool flush() override { return !_failed; }

	void finalize() override {
		if (_done) return;
		_done = true;
		if (_sync)
			fprintf(stderr, "VMU : %s : %u octets bruts en %u morceaux (%u en memoire son), relecture puis compression\n",
				_name.c_str(), (unsigned)_raw, (unsigned)_chunks.size(), (unsigned)_nAram);
		if (!_failed && !_name.hasSuffixIgnoreCase(".cfg") && !checkRaw()) {
			_failed = true; // la partie deja sur le VMU est gardee
		}
		if (!_failed) {
			if (_compress && !pack()) {
				_failed = true;
				fprintf(stderr, "VMU : %s : compression impossible (%u octets bruts, RAM libre %u Ko)\n", _name.c_str(),
					(unsigned)_raw, (unsigned)(emiHeapFreeBytes() / 1024));
			} else {
				writeVmu();
			}
		}
		if (!_name.hasSuffixIgnoreCase(".cfg")) {
			g_dcLastSaveFailed = _failed; // lu par savegameSave (grim.cpp)
			g_dcLastSaveFull = _failed && s_dcSaveFull;
			s_dcSaveFull = false;
			// echec d'une partie (log 016 : "le jeu n'a PAS ete sauvegarde", puis plantage au second essai, sans
			// journal) : journal sur la carte SD tout de suite, la cause y est
			if (_failed) {
				fprintf(stderr, "VMU : %s NON sauvegarde (%u octets bruts, RAM libre %u Ko) ; journal sur la carte SD\n",
					_name.c_str(), (unsigned)_raw, (unsigned)(emiHeapFreeBytes() / 1024));
				dc_log_save_sd();
			}
		}
	}

private:
	Common::String _name;
	bool _compress, _failed = false, _done = false, _sync = false;
	uint32 _raw = 0;
	static const uint32 kChunk = 8192;
	Common::Array<byte *> _chunks; // donnee brute, par morceaux de 8 Ko (tas morcele : pas de bloc a sa taille)
	Common::Array<size_t> _lens;
	// 02/12 : morceaux pleins ranges en memoire son (_chunks[i] NULL, adresse ARAM dans _aram[i]) ; lus a travers un
	// tampon d'un morceau (chunk(i)), toujours en avant ou presque (relecture, compression)
	Common::Array<uint32> _aram;
	uint32 _nAram = 0;
	bool _noAram = false;
	static byte s_cache[8192];
	static const VmuOut *s_cacheOwner;
	static uint32 s_cacheIdx;
	static const VmuOut *s_fetchOwner;
	const byte *chunk(uint32 i) const {
		if (_chunks[i]) return _chunks[i];
		if (s_cacheOwner != this || s_cacheIdx != i) {
			emiAramRead(_aram[i], s_cache, kChunk);
			s_cacheOwner = this;
			s_cacheIdx = i;
		}
		return s_cache;
	}
	static const uint8_t *fetch(size_t i) { return s_fetchOwner->chunk((uint32)i); }
	const char *_method = "brut";
	uint8_t *_packed = nullptr; // version compressee (ou brute rassemblee), ecrite a la place des morceaux
	uint32 _packedN = 0;

	byte at(uint32 i) const { return chunk(i / kChunk)[i % kChunk]; } // morceaux pleins sauf le dernier
	uint32 be32(uint32 i) const { return (uint32)at(i) << 24 | (uint32)at(i + 1) << 16 | (uint32)at(i + 2) << 8 | at(i + 3); }
	// 02/12 (partie efmi003 du VMU : toutes les sections avaient le meme contenu, celui d'un tampon qui ne gardait pas
	// ce qu'on y ecrivait ; a la relecture du nom, longueur negative -> la console redemarrait a l'ecran des
	// sauvegardes) : avant d'ecrire, la partie est relue. Sections bien enchainees, nom de la partie (SUBS) lisible,
	// sections qui ne commencent pas toutes par les memes octets. Sinon : rien n'est ecrit, l'ancienne partie reste.
	bool checkRaw() {
		const char *why = nullptr;
		uint32 p = 12, firstLen = 0, same = 0, multi = 0, subsOk = 0;
		byte first[8];
		if (_raw < 12 || be32(0) != MKTAG('R', 'S', 'A', 'V'))
			why = "en-tete RSAV absent";
		while (!why && p + 8 <= _raw) {
			const uint32 tag = be32(p), n = be32(p + 4);
			if (p + 8 + n > _raw) { why = "section qui depasse la fin"; break; }
			const uint32 b = p + 8;
			if (n >= 8) {
				multi++;
				if (!firstLen) {
					firstLen = n;
					for (int k = 0; k < 8; k++) first[k] = at(b + k);
				} else {
					bool eq = true;
					for (int k = 0; k < 8 && eq; k++) eq = at(b + k) == first[k];
					same += eq;
				}
			}
			if (tag == MKTAG('S', 'U', 'B', 'S')) {
				uint32 v = 0, i = 0;
				for (int sh = 0; sh < 35 && i < n; sh += 7) {
					const byte c = at(b + i++);
					v |= (uint32)(c & 0x7f) << sh;
					if (!(c & 0x80)) break;
				}
				const int32 len = (int32)((v >> 1) ^ (0u - (v & 1)));
				if (len <= 0 || len > 200 || i + (uint32)len > n || at(b + i + len - 1) != 0)
					why = "nom de la partie (SUBS) illisible";
				else
					subsOk = 1;
			}
			p = b + n;
		}
		if (!why && !subsOk) why = "section SUBS absente";
		if (!why && multi >= 4 && same + 1 >= multi) why = "toutes les sections commencent par les memes octets";
		if (!why) return true;
		fprintf(stderr, "VMU : %s ABIMEE avant l'ecriture (%s, %u octets bruts) : pas ecrite, la partie precedente reste\n",
			_name.c_str(), why, (unsigned)_raw);
		return false;
	}

	void freeChunks() {
		for (uint i = 0; i < _chunks.size(); i++) {
			free(_chunks[i]);
			if (i < _aram.size() && _aram[i]) emiAramFree(_aram[i]);
		}
		_chunks.clear();
		_lens.clear();
		_aram.clear();
		if (s_cacheOwner == this) s_cacheOwner = nullptr;
	}

	// donnee brute d'un seul tenant (reglages .cfg, non compresses : quelques centaines d'octets)
	bool gather() {
		_packed = (uint8_t *)dcSaveMem(_raw ? _raw : 1);
		if (!_packed) return false;
		uint32 off = 0;
		for (uint i = 0; i < _chunks.size(); i++) {
			memcpy(_packed + off, chunk(i), _lens[i]);
			off += (uint32)_lens[i];
		}
		_packedN = _raw;
		return true;
	}

	// remplace les morceaux (donnee brute) par leur version compressee
	bool pack() {
		const uint64 t0 = timer_ms_gettime64();
		uint8_t *out = nullptr;
		size_t n = 0;
		// parties : d'abord avec le dictionnaire predefini (partie ~15 a 25 % plus petite), sinon LZMA seul
		if (!_name.hasSuffixIgnoreCase(".cfg")) {
			size_t dn = 0;
			uint8_t *dict = dcLoadSaveDict(kDcSaveDictId, &dn);
			if (dict) {
				s_fetchOwner = this;
				g_dcLzChunkFetch = &VmuOut::fetch;
				n = dcLzmaPackChunks((const uint8_t *const *)_chunks.data(), _lens.data(), _chunks.size(), dict, dn,
					kDcSaveDictId, &out);
				g_dcLzChunkFetch = nullptr;
				free(dict);
				if (n)
					_method = kDcSaveDictId == 3 ? "LZMA + dictionnaire 3" : "LZMA + dictionnaire";
				else
					fprintf(stderr, "VMU : compression avec dictionnaire impossible (RAM libre %u Ko), LZMA seul\n",
						(unsigned)(emiHeapFreeBytes() / 1024));
			} else {
				fprintf(stderr, "VMU : savedict%d.bin absent du disque, LZMA seul\n", kDcSaveDictId);
			}
		}
		if (!n) {
			s_fetchOwner = this;
			g_dcLzChunkFetch = &VmuOut::fetch;
			n = dcLzmaPackChunks((const uint8_t *const *)_chunks.data(), _lens.data(), _chunks.size(), nullptr, 0, 0, &out);
			g_dcLzChunkFetch = nullptr;
		}
		if (n) {
			if (!strcmp(_method, "brut"))
				_method = "LZMA";
		} else {
			// repli : gzip, relu par wrapCompressedReadStream (inflate accepte toute fenetre <= 32 Ko). Log 006 : tas
			// morcele, meme le gzip ordinaire (~256 Ko de tables) refuse -> "compression impossible", partie perdue ;
			// essais de plus en plus petits (fenetre 32 -> 4 Ko, tables 256 -> ~24 Ko), un peu moins compresses
			// 01/12 (Flycast, vault) : LZMA (>= 256 Ko d'un seul tenant pour le hachage) et les 4 gzip refuses avec 3,8 Mo
			// libres : le tampon de sortie d'un seul tenant (taille de la partie brute, ~100 Ko) ne trouvait plus de trou.
			// Sortie maintenant par morceaux de 8 Ko, puis un seul bloc a la taille compressee (~30-40 Ko).
			static const int kZ[][2] = { { 15, 8 }, { 14, 7 }, { 13, 6 }, { 12, 5 } };
			for (uint k = 0; k < ARRAYSIZE(kZ) && !n; k++) {
				z_stream z;
				memset(&z, 0, sizeof z);
				if (deflateInit2(&z, 9, Z_DEFLATED, kZ[k][0] + 16, kZ[k][1], Z_DEFAULT_STRATEGY) != Z_OK) {
					fprintf(stderr, "VMU : gzip (fenetre %d Ko) : tables refusees\n", 1 << (kZ[k][0] - 10));
					continue;
				}
				static const uint kChunk = 8192;
				Common::Array<uint8_t *> chunks;
				uint inCh = 0; // morceau d'entree suivant
				int r = Z_OK;
				bool mem = true;
				while (r == Z_OK) {
					uint8_t *c = (uint8_t *)malloc(kChunk);
					if (!c) { mem = false; break; }
					chunks.push_back(c);
					z.next_out = c; z.avail_out = kChunk;
					while (z.avail_out) {
						if (!z.avail_in && inCh < _chunks.size()) {
							z.next_in = (Bytef *)chunk(inCh); z.avail_in = (uInt)_lens[inCh]; inCh++;
						}
						r = deflate(&z, inCh < _chunks.size() ? Z_NO_FLUSH : Z_FINISH);
						if (r == Z_STREAM_END || (r != Z_OK && r != Z_BUF_ERROR)) break;
						r = Z_OK;
					}
				}
				const uLong total = z.total_out;
				deflateEnd(&z);
				if (mem && r == Z_STREAM_END) {
					out = (uint8_t *)malloc(total);
					if (out) {
						for (uint i = 0; i < chunks.size(); i++) {
							const uLong off = (uLong)i * kChunk;
							memcpy(out + off, chunks[i], MIN<uLong>(kChunk, total - off));
						}
						n = total;
					}
				}
				for (uint i = 0; i < chunks.size(); i++)
					free(chunks[i]);
				if (!n)
					fprintf(stderr, "VMU : gzip (fenetre %d Ko) refuse (%s)\n", 1 << (kZ[k][0] - 10),
						!mem ? "morceau de sortie" : r != Z_STREAM_END ? "flux" : "bloc final");
				else if (k)
					fprintf(stderr, "VMU : gzip reduit (fenetre %d Ko), tas trop morcele pour le gzip ordinaire\n",
						1 << (kZ[k][0] - 10));
			}
			if (!n)
				return false;
			_method = "gzip";
		}
		_packed = out;
		_packedN = (uint32)n;
		freeChunks();
		fprintf(stderr, "VMU : compression %s, %u -> %u octets en %u ms\n", _method, (unsigned)_raw, (unsigned)n,
			(unsigned)(timer_ms_gettime64() - t0));
		dcSaveArenaLog("sauvegarde");
		return true;
	}

	void writeVmu() {
		const uint64 t0 = timer_ms_gettime64();
		if (!vmuFind()) { fprintf(stderr, "VMU : pas de carte memoire, %s non sauvegarde\n", _name.c_str()); _failed = true; return; }
		const Common::String vname = vmuName(_name);
		static uint8_t icon[512];
		vmuIcon(icon);
		vmu_pkg_t pkg;
		memset(&pkg, 0, sizeof pkg);
		const bool cfg = _name.hasSuffixIgnoreCase(".cfg");
		strcpy(pkg.desc_short, "Monkey Island 4");
		snprintf(pkg.desc_long, sizeof pkg.desc_long, "%s %s", cfg ? "Reglages" : "Partie", vname.c_str());
		strcpy(pkg.app_id, "EMI-DC");
		pkg.icon_cnt = 1; pkg.icon_anim_speed = 0; pkg.eyecatch_type = VMUPKG_EC_NONE;
		pkg.icon_pal[0] = 0x0000; pkg.icon_pal[1] = 0xF420; pkg.icon_pal[2] = 0xF26B; pkg.icon_pal[3] = 0xFFE0;
		pkg.icon_data = icon;
		if (!_packed && !gather()) { fputs("VMU : partie brute refusee par le tas\n", stderr); _failed = true; return; }
		pkg.data_len = (int)_packedN;
		pkg.data = _packed;
		// Partie : taille fixe de kDcSaveBlocks blocs (entete 128 octets + icone 512 comprises), completee par des
		// zeros (le decodeur LZMA s'arrete a la taille brute annoncee). Plus grosse : ecrite quand meme, a sa taille,
		// et signalee (le nombre de blocs annonce au joueur est alors a revoir).
		uint8_t *padded = nullptr;
		// place : blocs libres + blocs de l'ancien fichier du meme nom (remplace). 02/12 : la partie n'est completee a
		// kDcSaveBlocks que si cette place existe ; sinon elle est ecrite a sa taille reelle (log : efmi001 de 22480
		// octets refusee, 48 blocs pour 47 libres, alors que ses 46 blocs reels passaient).
		int freeBlocks = vmufs_free_blocks(g_vmuDev);
		{
			const VmuEntry *old = vmuLookup(vname);
			if (old) freeBlocks += (int)((old->size + 511) / 512);
		}
		if (!cfg) {
			const int cap = kDcSaveBlocks * 512 - 128 - 512;
			if (pkg.data_len <= cap && freeBlocks < kDcSaveBlocks) {
				fprintf(stderr, "VMU : %d blocs disponibles seulement : partie de %d octets ecrite a sa taille (%d blocs) au "
					"lieu de %d\n", freeBlocks, pkg.data_len, (pkg.data_len + 640 + 511) / 512, kDcSaveBlocks);
			} else if (pkg.data_len <= cap) {
				padded = (uint8_t *)calloc(cap, 1);
				if (padded) {
					memcpy(padded, pkg.data, pkg.data_len);
					fprintf(stderr, "VMU : partie de %d octets, completee a %d blocs (%d octets libres dans la partie)\n",
						pkg.data_len, kDcSaveBlocks, cap - pkg.data_len);
					pkg.data = padded;
					pkg.data_len = cap;
				}
			} else {
				fprintf(stderr, "VMU : DEPASSEMENT : partie de %d octets, %d blocs au lieu de %d\n", pkg.data_len,
					(pkg.data_len + 640 + 511) / 512, kDcSaveBlocks);
			}
		}
		uint8_t *out = nullptr; int outSize = 0;
		const int built = vmu_pkg_build(&pkg, &out, &outSize);
		free(padded);
		if (built < 0 || !out) { fputs("VMU : emballage impossible\n", stderr); _failed = true; return; }
		const int need = (outSize + 511) / 512;
		if (need > freeBlocks) {
			fprintf(stderr, "VMU : %s trop gros : %d blocs necessaires (%u Ko bruts, %u Ko compresses), %d disponibles\n",
				vname.c_str(), need, (unsigned)(_raw / 1024), (unsigned)(pkg.data_len / 1024), freeBlocks);
			free(out); _failed = true; s_dcSaveFull = true; return;
		}
		char path[48];
		snprintf(path, sizeof path, "%s/%s", g_vmuDir, vname.c_str());
		cacheDrop();
		// Ecriture en une operation (vmufs_write, VMUFS_OVERWRITE : l'ancien fichier est remplace), puis relecture
		// et comparaison octet par octet. Sur la vraie console (DreamShell), la partie n'etait jamais remplacee alors
		// que le jeu annoncait "Partie sauvegardee" : l'ancien chemin (fs_unlink puis fs_open/fs_write) ne
		// verifiait rien. Un echec est retente une fois, et signale (_failed).
		bool ok = false;
		int wr = 0;
		for (int attempt = 0; attempt < 2 && !ok; attempt++) {
			wr = vmufs_write(g_vmuDev, vname.c_str(), out, outSize, VMUFS_OVERWRITE);
			void *back = nullptr;
			int backN = 0;
			const int rr = wr < 0 ? -1 : vmufs_read(g_vmuDev, vname.c_str(), &back, &backN);
			ok = wr >= 0 && rr >= 0 && backN >= outSize && back && memcmp(back, out, outSize) == 0;
			if (!ok)
				fprintf(stderr, "VMU : %s essai %d : ecriture %d, relecture %d (%d octets sur %d)%s\n", path, attempt + 1, wr, rr,
					backN, outSize, (rr >= 0 && back && backN >= outSize) ? ", contenu different" : "");
			free(back);
		}
		free(out);
		g_vmuListOk = false;
		_failed = !ok;
		fprintf(stderr, "VMU : %s %s (%u Ko bruts, %d blocs, %d libres apres) en %u ms\n", path,
			_failed ? "ECHEC d'ecriture" : "ecrit et verifie", (unsigned)(_raw / 1024), need, vmufs_free_blocks(g_vmuDev),
			(unsigned)(timer_ms_gettime64() - t0));
	}
};

} // namespace

// Etat du VMU au demarrage (grim.cpp, patch vmuwarn2 -> dc_vmu_state, affiche par dc_menu.lua dc_vmu_watch) : 0 bon, 1 pas de carte,
// 2 pas assez de place et aucune partie a remplacer, 3 pas assez de place pour une NOUVELLE partie (remplacer une
// partie existante reste possible). Une partie fait toujours kDcSaveBlocks blocs (taille fixe).
int dcVmuStatus(int *freeBlocks) {
	*freeBlocks = 0;
	if (!vmuFind()) return 1;
	*freeBlocks = vmufs_free_blocks(g_vmuDev);
	if (*freeBlocks >= kDcSaveBlocks) return 0;
	if (!g_vmuListOk) vmuReadList();
	for (uint i = 0; i < g_vmuList.size(); i++)
		if (g_vmuList[i].name.hasSuffixIgnoreCase(".gsv")) return 3;
	return 2;
}

// Ecran d'avertissement : textes (par langue du jeu) et dessin, partages avec tools/tests/gate_preview.cpp
#include "dc_gate_text.h"
#include "dc_gate_draw.h"
#include "dc_disc_draw.h"

// Langue du jeu : dclang.txt ecrit sur le disque par build.sh (taille de artAll.m4b des donnees, qui differe
// selon la langue : table de detection de ScummVM), sinon taille de artAll.m4b s'il est sur le disque, sinon
// francais (le disque d'origine du portage). Codes de langue de ScummVM (br = portugais du Bresil).
const char *dcGameLanguage(const char *gamePath) {
	static char lang[8] = "";
	if (lang[0]) return lang;
	char p[128];
	snprintf(p, sizeof p, "%s/dclang.txt", gamePath);
	FILE *f = fopen(p, "r");
	if (f) {
		char buf[8] = "";
		if (fgets(buf, sizeof buf, f)) {
			int n = 0;
			while (n < 7 && buf[n] >= 'a' && buf[n] <= 'z') { lang[n] = buf[n]; n++; }
			lang[n] = 0;
		}
		fclose(f);
	}
	if (!lang[0]) {
		static const struct { long size; const char *code; } kSizes[] = {
			{18515664, "en"}, {18512568, "de"}, {18513451, "it"}, {18514404, "es"}, {18514420, "fr"},
			{18515747, "br"}, {18500052, "ru"}, {18751712, "pl"}};
		snprintf(p, sizeof p, "%s/artAll.m4b", gamePath);
		struct stat st;
		if (stat(p, &st) == 0)
			for (uint i = 0; i < ARRAYSIZE(kSizes); i++)
				if (st.st_size == kSizes[i].size) { strcpy(lang, kSizes[i].code); break; }
	}
	if (!lang[0]) strcpy(lang, "fr");
	fprintf(stderr, "Langue du jeu : %s\n", lang);
	return lang;
}

// patch dclang : lua_v2.cpp declare dcGameLanguage a l'interieur de namespace Grim (symbole Grim::dcGameLanguage)
namespace Grim {
const char *dcGameLanguage(const char *gamePath) { return ::dcGameLanguage(gamePath); }
}

// Ecran de demarrage (avant le PVR, police du BIOS dans le tampon d'image) si l'on ne pourra pas sauvegarder :
// impossible a passer par megarde (A, rien les 2 premieres secondes, bouton tenu au demarrage ignore). Un VMU branche
// pendant l'ecran est detecte et le jeu demarre seul. Textes dans la langue du jeu (anglais si la police du BIOS
// n'a pas les caracteres : russe, polonais). 02/12 : habille dans le style du jeu (nuit en mer, pavillon, parchemin,
// ton pirate ; retour : "cet ecran fait peur"), dessin dans dc_gate_draw.h, textes dans dc_gate_text.h.
static void gateText(uint16_t *fb, int x, int y, uint16_t fg, const char *s) {
	bfont_draw_str_ex(fb + y * 640 + x, 640, fg, 0x0000, 16, 0, s);
}

extern volatile uint32_t g_dcBeatSnd, g_dcBeatGame; // dc_console.cpp : chien de garde

// Fond des ecrans du demarrage (dcgate.bin, tools/emi_gate.py), rendu en sortie de portee ; absent : dessin d'origine
struct DcGateBg {
	uint16_t *p = nullptr;
	explicit DcGateBg(const char *gamePath) {
		char path[256];
		snprintf(path, sizeof path, "%s/dcgate.bin", gamePath);
		FILE *f = fopen(path, "rb");
		unsigned char h[24];
		if (f && fread(h, 1, 24, f) == 24 && !memcmp(h, "EMIGATE1", 8) && (h[8] | (h[9] << 8)) == 640 && (h[10] | (h[11] << 8)) == 480) {
			p = (uint16_t *)malloc(640 * 480 * 2);
			if (p && fread(p, 2, 640 * 480, f) == 640 * 480) {
				for (int k = 0; k < 4; k++) g_dcGatePanel[k] = h[12 + 2 * k] | (h[13 + 2 * k] << 8);
				g_dcGateBg = p;
			}
		}
		if (f) fclose(f);
		fprintf(stderr, "ECRAN : fond %s\n", g_dcGateBg ? "dcgate.bin (images du jeu PS2)" : "dessine (pas de dcgate.bin)");
	}
	~DcGateBg() { g_dcGateBg = nullptr; free(p); }
};

static uint32 dcGateButtons() {
	maple_device_t *cont = maple_enum_type(0, MAPLE_FUNC_CONTROLLER);
	if (!cont) return 0;
	const cont_state_t *cs = (const cont_state_t *)maple_dev_status(cont);
	return cs ? cs->buttons : 0;
}

// 03/12 : avertissement du tout debut, a chaque demarrage (portage fait par des fans, gratuit ; textes
// dc_gate_text.h). 03/12 matin : ecran a lui, anime (dc_disc_draw.h, dcdisc.bin de tools/emi_disclaimer.py) : le
// singe a la longue-vue lit le panneau et cligne des yeux, torches, meche qui brule. A ou START : texte complet
// s'il s'ecrit encore, sinon depart (apres 1,5 s) ; depart tout seul quand la meche est brulee (15 s).
// Sans dcdisc.bin : la scene fixe de l'ecran du VMU.
void dcDisclaimer(const char *gamePath) {
	const char *lc = dcGameLanguage(gamePath);
	const DcDisclaimerLang *L = &kDcDisclaimer[1];
	for (uint i = 0; i < ARRAYSIZE(kDcDisclaimer); i++)
		if (!strcmp(kDcDisclaimer[i].code, lc)) L = &kDcDisclaimer[i];
	uint16_t *fb = (uint16_t *)vram_s;
	// fond anime
	uint8_t *buf = nullptr;
	uint16_t *base = nullptr;
	DcDisc d;
	bool anim = false;
	{
		char path[256];
		snprintf(path, sizeof path, "%s/dcdisc.bin", gamePath);
		FILE *f = fopen(path, "rb");
		long n = 0;
		if (f && !fseek(f, 0, SEEK_END) && (n = ftell(f)) > 0 && n < (2 << 20) && !fseek(f, 0, SEEK_SET)) {
			buf = (uint8_t *)memalign(32, n);
			base = (uint16_t *)memalign(32, 640 * 480 * 2);
			anim = buf && base && fread(buf, 1, n, f) == (size_t)n && dcDiscParse(&d, buf, n);
		}
		if (f) fclose(f);
		fprintf(stderr, "ECRAN : avertissement %s\n", anim ? "anime (dcdisc.bin)" : "fixe (pas de dcdisc.bin lisible)");
	}
	const uint64 t0 = timer_ms_gettime64();
	int lastBlink = -1, typed = 0;
	bool held = true, skipped = false;
	if (anim) {
		memcpy(base, d.bg, 640 * 480 * 2);
		memcpy(fb, base, 640 * 480 * 2);
		const int total = dcDiscTotal(L->title, L->lines, 5);
		for (;;) {
			const uint64 now = timer_ms_gettime64();
			const int t = (int)(now - t0);
			const int want = skipped ? total : (dcDiscTyped(t) < total ? dcDiscTyped(t) : total);
			if (want > typed) {
				dcDiscChars(d, base, gateText, L->title, L->lines, 5, typed, want);
				dcDiscChars(d, fb, gateText, L->title, L->lines, 5, typed, want);
				typed = want;
			}
			dcDiscAnimate(d, base, fb, t);
			const int blink = typed < total || t < 1500 ? 0 : 1 + ((t / 600) & 1);
			if (blink != lastBlink) {
				lastBlink = blink;
				dcDiscPrompt(d, base, fb, gateText, L->prompt, blink);
			}
			const uint32 buttons = dcGateButtons();
			if (!held && (buttons & (CONT_A | CONT_START))) {
				if (typed < total) skipped = true;
				else if (t >= 1500) break;
			}
			if (t >= kDcDiscFuseMs + 500) break;
			held = (buttons & (CONT_A | CONT_B | CONT_START)) != 0;
			g_dcBeatSnd = g_dcBeatSnd + 1;
			g_dcBeatGame = g_dcBeatGame + 1;
			thd_sleep(20);
		}
	} else {
		DcGateBg bg(gamePath);
		const int promptY = dcGateScene(fb, gateText, L->title, L->lines, 5);
		for (;;) {
			const uint64 now = timer_ms_gettime64();
			const int blink = now - t0 < 1500 ? 0 : 1 + (int)(((now - t0) / 600) & 1);
			if (blink != lastBlink) {
				lastBlink = blink;
				dcGatePrompt(fb, gateText, promptY, L->prompt, blink);
			}
			const uint32 buttons = dcGateButtons();
			if (now - t0 >= 1500 && !held && (buttons & (CONT_A | CONT_START))) break;
			if (now - t0 >= 15000) break;
			held = (buttons & (CONT_A | CONT_B | CONT_START)) != 0;
			g_dcBeatSnd = g_dcBeatSnd + 1;
			g_dcBeatGame = g_dcBeatGame + 1;
			thd_sleep(30);
		}
	}
	free(base);
	free(buf);
	memset(vram_s, 0, 640 * 480 * 2);
	fprintf(stderr, "ECRAN : avertissement du debut vu (%u ms, textes %s)\n", (unsigned)(timer_ms_gettime64() - t0), L->code);
}

void dcVmuGate(const char *gamePath) {
	int freeBlocks = 0;
	int st = dcVmuStatus(&freeBlocks);
	if (!st) return;
	const char *lc = dcGameLanguage(gamePath);
	const DcGateLang *L = &kDcGate[1]; // anglais par defaut
	for (uint i = 0; i < ARRAYSIZE(kDcGate); i++)
		if (!strcmp(kDcGate[i].code, lc)) L = &kDcGate[i];
	fprintf(stderr, "VMU : ecran d'avertissement (etat %d, %d blocs libres, textes %s)\n", st, freeBlocks, L->code);
	// fond fait avec les images du jeu PS2 (dcgate.bin, tools/emi_gate.py) ; absent : dessin d'origine
	DcGateBg bg(gamePath);
	uint16_t *fb = (uint16_t *)vram_s;
	const uint64 t0 = timer_ms_gettime64();
	uint64 lastCheck = t0;
	int lastSt = -1, lastFree = -1, lastBlink = -1, promptY = 0;
	bool held = true; // un bouton tenu au demarrage ne compte pas : il faut le relacher puis appuyer
	for (;;) {
		const uint64 now = timer_ms_gettime64();
		if (now - lastCheck >= 500) {
			lastCheck = now;
			st = dcVmuStatus(&freeBlocks);
			if (!st) {
				dcGateScene(fb, gateText, L->found, nullptr, 0);
				thd_sleep(1200);
				memset(vram_s, 0, 640 * 480 * 2);
				fprintf(stderr, "VMU : carte memoire branchee pendant l'avertissement, demarrage\n");
				return;
			}
		}
		// invite qui clignote (eteinte les 2 premieres secondes : A n'y est pas encore pris en compte)
		const int blink = now - t0 < 2000 ? 0 : 1 + (int)(((now - t0) / 600) & 1);
		if (st != lastSt || freeBlocks != lastFree) {
			lastSt = st; lastFree = freeBlocks; lastBlink = -1;
			const char *title = st == 1 ? L->noCardTitle : st == 2 ? L->fullTitle : L->tightTitle;
			const char *const *src = st == 1 ? L->noCard : st == 2 ? L->full : L->tight;
			char lines[5][64];
			const char *lp[5];
			const int n = dcGateFormat(src, freeBlocks, kDcSaveBlocks, lines);
			for (int i = 0; i < n; i++) lp[i] = lines[i];
			promptY = dcGateScene(fb, gateText, title, lp, n);
		}
		if (blink != lastBlink) {
			lastBlink = blink;
			dcGatePrompt(fb, gateText, promptY, L->play, blink);
		}
		const uint32 buttons = dcGateButtons();
		const bool any = (buttons & (CONT_A | CONT_B | CONT_START)) != 0;
		if (now - t0 >= 2000 && !held) {
			// A suffit (retour du 30/11 : la confirmation par START etait de trop)
			if (buttons & CONT_A) {
				fprintf(stderr, "VMU : avertissement confirme, jeu sans sauvegarde possible\n");
				memset(vram_s, 0, 640 * 480 * 2);
				return;
			}
		}
		held = any; // chaque action demande un nouvel appui
		// chien de garde : l'ecran attend le joueur, ce n'est pas un blocage (log 002 : fausse alerte au bout de 3 s,
		// journal ecrit sur la carte SD pendant l'ecran, et l'alerte ne pouvait plus servir pour un vrai blocage)
		g_dcBeatSnd = g_dcBeatSnd + 1;
		g_dcBeatGame = g_dcBeatGame + 1;
		thd_sleep(30);
	}
}

namespace {

// 01/12 : partie LZMA lue au fil de la lecture (dcLzmaStream*), sortie gardee par morceaux de 8 Ko (retours en
// arriere de SaveGame::beginSection). Le menu de chargement ne lit que le debut (en-tete, vignette) : il ne decode
// que quelques Ko au lieu de toute la partie dans un bloc de sa taille (refuse dans un tas morcele : "illisible").
class DcLzmaReadStream : public Common::SeekableReadStream {
public:
	DcLzmaReadStream(byte *packed, void *h, uint32 raw) : _packed(packed), _h(h), _size(raw) {}
	~DcLzmaReadStream() override {
		if (_sync) dc_log_sync_load(false);
		dcLzmaStreamClose(_h);
		free(_packed);
		for (uint i = 0; i < _chunks.size(); i++)
			free(_chunks[i]);
	}
	bool eos() const override { return _eos; }
	bool err() const override { return _err; }
	void clearErr() override { _err = false; _eos = false; }
	int64 pos() const override { return _pos; }
	int64 size() const override { return _size; }
	bool seek(int64 offset, int whence = SEEK_SET) override {
		int64 p = whence == SEEK_SET ? offset : whence == SEEK_CUR ? _pos + offset : _size + offset;
		if (p < 0 || p > (int64)_size)
			return false;
		_pos = (uint32)p;
		_eos = false;
		return true;
	}
	uint32 read(void *dataPtr, uint32 dataSize) override {
		// 02/12 (redemarrage sans trace au rechargement de la partie 4) : une partie lue au-dela de 32 Ko est un vrai
		// chargement (le menu ne lit que l'en-tete et la vignette) : journal ligne a ligne jusqu'a la fin de la lecture
		if (!_sync && _pos > 32 * 1024) {
			_sync = true;
			dc_log_sync_load(true);
		}
		if (_pos + dataSize > _size) {
			dataSize = _size - _pos;
			_eos = true;
		}
		if (!decodeTo(_pos + dataSize)) {
			_err = true;
			dataSize = _done > _pos ? _done - _pos : 0;
		}
		byte *out = (byte *)dataPtr;
		uint32 got = 0;
		while (got < dataSize) {
			const uint32 at = _pos + got;
			const uint32 c = at / kChunk, off = at % kChunk;
			const uint32 k = MIN<uint32>(kChunk - off, dataSize - got);
			memcpy(out + got, _chunks[c] + off, k);
			got += k;
		}
		_pos += got;
		return got;
	}

private:
	static const uint32 kChunk = 8192;
	byte *_packed;
	void *_h;
	uint32 _size, _pos = 0, _done = 0;
	bool _eos = false, _err = false, _sync = false;
	Common::Array<byte *> _chunks;

	bool decodeTo(uint32 target) {
		while (_done < target) {
			if (!_h)
				return false;
			if (_done / kChunk >= _chunks.size()) {
				byte *c = (byte *)dcSaveMem(kChunk); // reserve : rendue a la fin du chargement
				if (!c) {
					fprintf(stderr, "VMU : lecture de la partie, morceau de 8 Ko refuse\n");
					return false;
				}
				_chunks.push_back(c);
			}
			const uint32 off = _done % kChunk;
			const uint32 want = MIN<uint32>(kChunk - off, _size - _done);
			int e = 0;
			const size_t k = dcLzmaStreamRead(_h, _chunks[_done / kChunk] + off, want, &e);
			if (!k || e) {
				fprintf(stderr, "VMU : lecture de la partie, flux LZMA abime a %u / %u octets\n", (unsigned)_done,
					(unsigned)_size);
				return false;
			}
			_done += (uint32)k;
			if (_done == _size) { // tout decode : fenetre et donnees compressees rendues
				if (_size > 32 * 1024)
					dcSaveArenaLog("lecture d'une partie");
				dcLzmaStreamClose(_h);
				_h = nullptr;
				free(_packed);
				_packed = nullptr;
			}
		}
		return true;
	}
};

byte VmuOut::s_cache[8192];
const VmuOut *VmuOut::s_cacheOwner = nullptr;
uint32 VmuOut::s_cacheIdx = 0;
const VmuOut *VmuOut::s_fetchOwner = nullptr;

class DcVmuSaveManager : public Common::SaveFileManager {
public:
	Common::OutSaveFile *openForSaving(const Common::String &name, bool compress) override {
		if (!vmuFind()) { setError(Common::kWritingFailed, "pas de VMU"); g_dcLastSaveFailed = true; return nullptr; }
		return new Common::OutSaveFile(new VmuOut(name, compress));
	}
	Common::InSaveFile *openForLoading(const Common::String &name) override {
		Common::SeekableReadStream *s = openRawFile(name);
		if (!s) return nullptr;
		// LZMA avec dictionnaire ("EMLD") ou seul ("EMLZ") ; sinon gzip ou brut (anciennes parties)
		byte head[4];
		const bool dict = s->read(head, 4) == 4 && !memcmp(head, "EMLD", 4);
		if (dict || !memcmp(head, "EMLZ", 4)) {
			const uint32 n = (uint32)s->size();
			byte *packed = (byte *)dcSaveMem(n);
			s->seek(0);
			if (!packed || s->read(packed, n) != n) { free(packed); delete s; return nullptr; }
			delete s;
			uint8_t *d = nullptr;
			size_t dn = 0;
			if (dict) {
				const int id = dcLzmaDictId(packed, n);
				d = dcLoadSaveDict(id, &dn);
				if (!d) {
					fprintf(stderr, "VMU : %s : savedict%d.bin absent du disque\n", name.c_str(), id);
					free(packed);
					return nullptr;
				}
			}
			size_t rawN = 0;
			void *h = dcLzmaStreamOpen(packed, n, d, dn, &rawN);
			free(d);
			if (!h) {
				free(packed);
				fprintf(stderr, "VMU : %s illisible (LZMA%s, RAM libre %u Ko)\n", name.c_str(), dict ? " + dictionnaire" : "",
					(unsigned)(emiHeapFreeBytes() / 1024));
				return nullptr;
			}
			return new DcLzmaReadStream(packed, h, (uint32)rawN);
		}
		s->seek(0);
		return Common::wrapCompressedReadStream(s);
	}
	Common::InSaveFile *openRawFile(const Common::String &name) override {
		if (!vmuFind()) return nullptr;
		const Common::String vname = vmuName(name);
		if (!vmuLookup(vname)) return nullptr; // absent : sans acces au VMU
		// le menu de chargement ouvre chaque partie deux fois de suite (donnees puis vignette) : derniere lecture
		// gardee en memoire (un acces Maple a 100 Ko prend plusieurs secondes sur la console)
		if (g_cacheOk && g_cacheName.equalsIgnoreCase(vname) && g_cacheDev == g_vmuDev) {
			byte *copy = (byte *)malloc(g_cacheLen);
			if (copy) {
				memcpy(copy, g_cache, g_cacheLen);
				return new Common::MemoryReadStream(copy, g_cacheLen, DisposeAfterUse::YES);
			}
		}
		char path[48];
		snprintf(path, sizeof path, "%s/%s", g_vmuDir, vname.c_str());
		ssize_t total = 0;
		uint8_t *buf = vmuRawRead(path, &total);
		if (!buf) return nullptr;
		vmu_pkg_t pkg;
		if (vmu_pkg_parse(buf, total, &pkg) < 0 || pkg.data_len <= 0 || pkg.data_len > total) {
			fprintf(stderr, "VMU : %s illisible (entete)\n", path);
			free(buf); return nullptr;
		}
		byte *copy = (byte *)malloc(pkg.data_len);
		if (!copy) { free(buf); return nullptr; }
		memcpy(copy, pkg.data, pkg.data_len);
		const int len = pkg.data_len;
		free(buf);
		cacheStore(vname, copy, len);
		return new Common::MemoryReadStream(copy, len, DisposeAfterUse::YES);
	}
	bool removeSavefile(const Common::String &name) override {
		if (!vmuFind()) return false;
		char path[48];
		snprintf(path, sizeof path, "%s/%s", g_vmuDir, vmuName(name).c_str());
		g_vmuListOk = false;
		cacheDrop();
		return fs_unlink(path) == 0;
	}
	Common::StringArray listSavefiles(const Common::String &pattern) override {
		Common::StringArray r;
		if (!vmuFind()) return r;
		if (!g_vmuListOk) vmuReadList();
		for (uint i = 0; i < g_vmuList.size(); i++)
			if (g_vmuList[i].name.matchString(pattern, true)) r.push_back(g_vmuList[i].name);
		return r;
	}
	void updateSavefilesList(Common::StringArray &) override {}
	bool exists(const Common::String &name) override {
		return vmuFind() && vmuLookup(vmuName(name)) != nullptr;
	}
};

} // namespace

Common::SaveFileManager *dcCreateVmuSaveManager() { return new DcVmuSaveManager(); }
