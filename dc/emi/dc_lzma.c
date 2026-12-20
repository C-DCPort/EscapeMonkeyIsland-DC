// Compression LZMA des sauvegardes VMU : voir dc_lzma.h
#include <stdio.h>
#include "dc_lzma.h"
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "../third_party/lzma/LzmaEnc.h"
#include "../third_party/lzma/LzmaDec.h"

// Log 008 : le premier essai (dictionnaire 32 Ko, ~0,5 Mo de tables) peut etre refuse par un tas morcele ; ce refus est
// prevu (essais suivants plus petits), mais passe par malloc il vidait la reserve de secours de dc_heap.cpp, qui
// manquait ensuite pour un vrai manque de memoire (plantage a la sauvegarde apres une longue partie). Allocation
// directe, sans reserve ; free (dc_heap) reconnait ces blocs sans en-tete.
extern void *__real_malloc(size_t);
// 01/12 : reserve de la sauvegarde (dc_heap.cpp, prise au demarrage d'un seul tenant) d'abord, tas ensuite. free (dc_heap)
// rend un bloc de la reserve a la reserve.
void *dc_save_alloc(size_t n);
static void *dcSaveMem(size_t n) { void *p = dc_save_alloc(n); return p ? p : __real_malloc(n); }
// 02/12 : la fenetre de 64 Ko (dictionnaire savedict2 a portee) demande ~820 Ko au codeur, dont deux tables de mots
// de 32 bits (hachage 292 Ko, chaine 256 Ko) ; a Lucre (330 Ko libres dans le tas) elles etaient refusees. Repli : ces
// grosses tables en memoire video (2,5 Mo libres pendant la sauvegarde ; acces de 32 bits seulement, par l'adresse
// rendue par pvr_mem_malloc, comme la trace du tas). Plus lent, mais seulement quand la RAM manque.
size_t g_dcLzVramBytes = 0;
#ifdef _arch_dreamcast
#include <dc/pvr.h>
void *dc_pvr_borrow_vram(size_t bytes); // pvr_hal_kos.cpp
static int g_dcLzVramEvict = 0;
static int dcIsVram(const void *a) { const uintptr_t x = (uintptr_t)a; return x >= 0xa4000000u && x < 0xa6000000u; }
#endif
static void *szAlloc(ISzAllocPtr p, size_t size) {
	(void)p;
	void *r = dcSaveMem(size);
#ifdef _arch_dreamcast
	if (!r && size >= 192 * 1024 && pvr_mem_available() > size + 1024 * 1024) {
		r = (void *)pvr_mem_malloc(size);
		if (r) g_dcLzVramBytes += size;
	}
	// 02/12 (log 024) : VRAM libre trop faible ou morcelee -> le decor est evince pour faire la place (pvr_hal_kos.cpp ;
	// il se recharge apres la sauvegarde, une image lente)
	if (!r && size >= 192 * 1024) {
		r = dc_pvr_borrow_vram(size);
		if (r) { g_dcLzVramBytes += size; g_dcLzVramEvict = 1; }
	}
#endif
	return r;
}
static void szFree(ISzAllocPtr p, void *a) {
	(void)p;
#ifdef _arch_dreamcast
	if (a && dcIsVram(a)) { pvr_mem_free((pvr_ptr_t)a); return; }
#endif
	free(a);
}
static const ISzAlloc g_alloc = { szAlloc, szFree };

int dcLzmaIs(const uint8_t *in, size_t n) { return n >= DC_LZMA_HEAD && !memcmp(in, "EMLZ", 4); }

// ---- 01/12 : codage sans gros bloc d'un seul tenant ----
// Journal Flycast du 01/12 : 3,8 Mo libres mais tas morcele, LZMA refuse a chaque essai (un bloc de 0,5 Mo pour
// le hachage + l'arbre, plus un tampon de sortie a la taille de la partie). Maintenant : hachage a 3 octets de 64 Ko
// (g_dcLzHashBits, LzFind.c), arbre dans un bloc a part (8 octets par position du dictionnaire), sortie par
// morceaux de 8 Ko rassembles a la fin dans un bloc a la taille compressee. Le format ne change pas (decodeur
// inchange, parties anciennes et nouvelles relues pareil).
#define DC_CHUNK 8192
#define DC_MAX_CHUNKS 96
typedef struct {
	ISeqOutStream vt; // en premier : le codeur passe &vt
	uint8_t *ch[DC_MAX_CHUNKS];
	size_t nch, fill, total;
	int fail;
} DcChunkOut;

static size_t dcChunkWrite(ISeqOutStreamPtr pp, const void *buf, size_t size) {
	DcChunkOut *o = (DcChunkOut *)(void *)pp;
	const uint8_t *b = (const uint8_t *)buf;
	size_t done = 0;
	while (done < size) {
		if (!o->nch || o->fill == DC_CHUNK) {
			if (o->nch == DC_MAX_CHUNKS) { o->fail = 1; return done; }
			o->ch[o->nch] = (uint8_t *)__real_malloc(DC_CHUNK);
			if (!o->ch[o->nch]) o->ch[o->nch] = (uint8_t *)dc_save_alloc(DC_CHUNK);
			if (!o->ch[o->nch]) { o->fail = 1; return done; }
			o->nch++;
			o->fill = 0;
		}
		size_t k = DC_CHUNK - o->fill;
		if (k > size - done) k = size - done;
		memcpy(o->ch[o->nch - 1] + o->fill, b + done, k);
		o->fill += k;
		done += k;
		o->total += k;
	}
	return size;
}

static void dcChunkFree(DcChunkOut *o) {
	for (size_t i = 0; i < o->nch; i++) free(o->ch[i]);
	o->nch = 0;
}

// codage du flux dictionnaire (presetLen octets, non codes) + morceaux (allLen en tout) ; resultat : bloc de
// head + taille compressee, les props a out[8..13)
// entree : dictionnaire predefini (non code) puis les morceaux de la partie, lus par le codeur au fur et a mesure
typedef struct {
	ISeqInStream vt; // en premier
	const uint8_t *dict;
	size_t dictN;
	const uint8_t *const *ch;
	const size_t *len;
	size_t nch, i, off, dictOff;
} DcChunkIn;

const uint8_t *(*g_dcLzChunkFetch)(size_t i) = NULL;

static SRes dcChunkRead(ISeqInStreamPtr pp, void *buf, size_t *size) {
	DcChunkIn *in = (DcChunkIn *)(void *)pp;
	uint8_t *b = (uint8_t *)buf;
	size_t got = 0;
	while (got < *size) {
		const uint8_t *src;
		size_t k;
		if (in->dictOff < in->dictN) {
			src = in->dict + in->dictOff;
			k = in->dictN - in->dictOff;
		} else if (in->i < in->nch) {
			if (in->off == in->len[in->i]) { in->i++; in->off = 0; continue; }
			src = (in->ch[in->i] ? in->ch[in->i] : g_dcLzChunkFetch(in->i)) + in->off;
			k = in->len[in->i] - in->off;
		} else {
			break;
		}
		if (k > *size - got) k = *size - got;
		memcpy(b + got, src, k);
		got += k;
		if (in->dictOff < in->dictN) in->dictOff += k; else in->off += k;
	}
	*size = got;
	return SZ_OK;
}

static size_t dcEncode(const uint8_t *dict, size_t presetLen, const uint8_t *const *ch, const size_t *len, size_t nch,
		size_t allLen, unsigned dictLog, int bt, size_t head, uint8_t **out) {
	*out = NULL;
	CLzmaEncProps p;
	LzmaEncProps_Init(&p);
	p.level = 9;
	p.dictSize = 1u << dictLog;
	// lc 1 / pb = lp = 0 : -1,7 % sur une partie reelle ; pb = lp = 0 aussi pour le dictionnaire predefini (la
	// position dans le flux, decalee du dictionnaire, n'entre pas en compte)
	p.lc = 1; p.lp = 0; p.pb = 0;
	p.algo = 1;
	p.fb = 273;
	p.btMode = bt;
	p.numHashBytes = bt ? 3 : 4;
	p.numThreads = 1;
	p.reduceSize = allLen;
	DcChunkOut o;
	memset(&o, 0, sizeof o);
	o.vt.Write = dcChunkWrite;
	uint8_t props[5];
	SizeT propsSize = 5;
	g_dcLzHashBits = 13; // hachage de 32 Ko (reserve de la sauvegarde)
	DcChunkIn in;
	memset(&in, 0, sizeof in);
	in.vt.Read = dcChunkRead;
	in.dict = dict; in.dictN = presetLen; in.ch = ch; in.len = len; in.nch = nch;
	const SRes r = LzmaEncodeDcSeq(&o.vt, &in.vt, presetLen, allLen, &p, props, &propsSize, &g_alloc, &g_alloc);
	g_dcLzHashBits = 0;
	uint8_t *buf = NULL;
	if (r == SZ_OK && !o.fail && propsSize == 5)
		buf = (uint8_t *)dcSaveMem(head + o.total); // codeur deja rendu : la reserve est libre
	if (buf) {
		size_t off = head;
		for (size_t i = 0; i < o.nch; i++) {
			const size_t k = (i + 1 < o.nch) ? DC_CHUNK : o.fill;
			memcpy(buf + off, o.ch[i], k);
			off += k;
		}
		memcpy(buf + 8, props, 5);
	}
	const size_t total = o.total;
	dcChunkFree(&o);
	if (!buf) return 0;
	*out = buf;
	return head + total;
}

// 01/12 : fenetre de 16 Ko (arbre 128 Ko), puis 8 Ko (64 Ko) : le codeur tient dans la reserve de la sauvegarde
// (~360 Ko en tout). Entree par morceaux (partie gardee par morceaux de 8 Ko), sans bloc a la taille de la partie.
size_t dcLzmaPackChunks(const uint8_t *const *ch, const size_t *len, size_t nch, const uint8_t *dict, size_t dictN,
		int dictId, uint8_t **out) {
	*out = NULL;
	if (dict && (!dictN || dictN > 0xffff)) return 0;
	if (!dict) dictN = 0;
	size_t n = 0;
	for (size_t i = 0; i < nch; i++) n += len[i];
	size_t res = 0;
	g_dcLzVramBytes = 0;
	// 02/12 : fenetre de 64 Ko en chaines de hachage (hc4 : 4 octets par position, ~256 Ko d'un bloc) d'abord : le
	// dictionnaire predefini (savedict2, 64 Ko) reste a portee pendant toute la partie (-25 a -40 % mesure sur PC) ;
	// sinon, comme avant, arbre binaire de 16 puis 8 Ko de fenetre.
	res = dcEncode(dict, dictN, ch, len, nch, dictN + n, 16, 0, dict ? DC_LZMAD_HEAD : DC_LZMA_HEAD, out);
	if (res && g_dcLzVramBytes)
		fprintf(stderr, "VMU : RAM insuffisante, %u Ko des tables du codeur pris en memoire video%s\n", (unsigned)(g_dcLzVramBytes / 1024),
#ifdef _arch_dreamcast
			g_dcLzVramEvict ? " (decor evince pour la place)" : "");
	g_dcLzVramEvict = 0;
#else
			"");
#endif
	g_dcLzVramBytes = 0;
	if (!res)
		fprintf(stderr, "VMU : fenetre de 64 Ko refusee (RAM et memoire video), fenetre de 16 Ko (dictionnaire peu utile)\n");
	for (unsigned d = 14; d >= 13 && !res; d--)
		res = dcEncode(dict, dictN, ch, len, nch, dictN + n, d, 1, dict ? DC_LZMAD_HEAD : DC_LZMA_HEAD, out);
	if (res) {
		uint8_t *b = *out;
		memcpy(b, dict ? "EMLD" : "EMLZ", 4);
		b[4] = (uint8_t)n; b[5] = (uint8_t)(n >> 8); b[6] = (uint8_t)(n >> 16); b[7] = (uint8_t)(n >> 24);
		if (dict) {
			b[13] = (uint8_t)dictId;
			b[14] = (uint8_t)dictN; b[15] = (uint8_t)(dictN >> 8);
		}
	}
	return res;
}

// Repli gzip de dc_vmu.cpp si tous les essais echouent (deux fois plus de blocs VMU).
size_t dcLzmaPack(const uint8_t *in, size_t n, uint8_t **out) {
	return dcLzmaPackChunks(&in, &n, 1, NULL, 0, 0, out);
}

int dcLzmaUnpack(const uint8_t *in, size_t n, uint8_t **out, size_t *outN) {
	*out = NULL;
	*outN = 0;
	if (!dcLzmaIs(in, n)) return 0;
	const size_t raw = in[4] | in[5] << 8 | in[6] << 16 | (size_t)in[7] << 24;
	if (raw > (16u << 20)) return 0;
	uint8_t *buf = (uint8_t *)malloc(raw ? raw : 1);
	if (!buf) return 0;
	SizeT dl = raw, sl = n - DC_LZMA_HEAD;
	ELzmaStatus st;
	const SRes r = LzmaDecode(buf, &dl, in + DC_LZMA_HEAD, &sl, in + 8, 5, LZMA_FINISH_ANY, &st, &g_alloc); // ANY : zeros de remplissage apres le flux
	if (r != SZ_OK || dl != raw) { free(buf); return 0; }
	*out = buf;
	*outN = raw;
	return 1;
}

// ---- dictionnaire predefini ----
void LzmaDec_InitDicAndState(CLzmaDec *p, BoolInt initDic, BoolInt initState); // LzmaDec.c (sans prototype public)
// Fenetre de 64 Ko (dictionnaire de 32 Ko + debut de la partie) : un bloc de 768 Ko pour l'arbre, puis 32 Ko (512 Ko,
// dictionnaire en partie hors de portee) si le tas le refuse ; sinon l'appelant revient a dcLzmaPack.
// Mesure (tools/emi_savedict.py, partie du manoir, dictionnaire fait de 4 parties plus anciennes) : 15871 -> 13663
// octets a 64 Ko, 14889 a 32 Ko.
size_t dcLzmaPackDict(const uint8_t *in, size_t n, const uint8_t *dict, size_t dictN, int dictId, uint8_t **out) {
	*out = NULL;
	if (!dict) return 0;
	return dcLzmaPackChunks(&in, &n, 1, dict, dictN, dictId, out);
}

int dcLzmaDictId(const uint8_t *in, size_t n) {
	return (n >= DC_LZMAD_HEAD && !memcmp(in, "EMLD", 4)) ? in[13] : -1;
}

int dcLzmaUnpackDict(const uint8_t *in, size_t n, const uint8_t *dict, size_t dictN, uint8_t **out, size_t *outN) {
	*out = NULL;
	*outN = 0;
	if (dcLzmaDictId(in, n) < 0 || !dict) return 0;
	const size_t raw = in[4] | in[5] << 8 | in[6] << 16 | (size_t)in[7] << 24;
	const size_t dn = in[14] | in[15] << 8;
	if (raw > (16u << 20) || dn != dictN) return 0;
	uint8_t *buf = (uint8_t *)malloc(dn + raw);
	if (!buf) return 0;
	memcpy(buf, dict, dn);
	CLzmaDec dec;
	LzmaDec_CONSTRUCT(&dec)
	if (LzmaDec_AllocateProbs(&dec, in + 8, 5, &g_alloc) != SZ_OK) { free(buf); return 0; }
	dec.dic = buf;
	dec.dicBufSize = dn + raw;
	dec.dicPos = dn;
	LzmaDec_InitDicAndState(&dec, 1, 1);
	dec.processedPos = (UInt32)dn; // les distances peuvent remonter dans le dictionnaire
	SizeT sl = n - DC_LZMAD_HEAD;
	ELzmaStatus st;
	const SRes r = LzmaDec_DecodeToDic(&dec, dn + raw, in + DC_LZMAD_HEAD, &sl, LZMA_FINISH_ANY, &st); // ANY : zeros de remplissage
	LzmaDec_FreeProbs(&dec, &g_alloc);
	if (r != SZ_OK || dec.dicPos != dn + raw) { free(buf); return 0; }
	memmove(buf, buf + dn, raw);
	*out = buf; // bloc de dn + raw octets, les raw premiers utiles
	*outN = raw;
	return 1;
}

// ---- decodage au fil de la lecture : voir dc_lzma.h ----
typedef struct {
	CLzmaDec dec;
	const uint8_t *src;
	size_t srcLeft;
	size_t raw, done; // taille brute, octets deja rendus
	size_t outPos;    // debut des octets decodes pas encore rendus dans la fenetre
	int err;
} DcLzmaStream;

void *dcLzmaStreamOpen(const uint8_t *in, size_t n, const uint8_t *dict, size_t dictN, size_t *rawN) {
	const int isDict = dcLzmaDictId(in, n) >= 0;
	const size_t head = isDict ? DC_LZMAD_HEAD : DC_LZMA_HEAD;
	if (n < head || (!isDict && !dcLzmaIs(in, n))) return NULL;
	const size_t raw = in[4] | in[5] << 8 | in[6] << 16 | (size_t)in[7] << 24;
	if (raw > (16u << 20)) return NULL;
	if (isDict && (!dict || dictN != (size_t)(in[14] | in[15] << 8))) return NULL;
	CLzmaProps pr;
	if (LzmaProps_Decode(&pr, in + 8, 5) != SZ_OK) return NULL;
	size_t w = pr.dicSize < 4096 ? 4096 : pr.dicSize;
	if (w > (1u << 20)) return NULL;
	DcLzmaStream *st = (DcLzmaStream *)dcSaveMem(sizeof *st);
	if (!st) return NULL;
	memset(st, 0, sizeof *st);
	LzmaDec_CONSTRUCT(&st->dec)
	if (LzmaDec_AllocateProbs(&st->dec, in + 8, 5, &g_alloc) != SZ_OK) { free(st); return NULL; }
	st->dec.dic = (Byte *)dcSaveMem(w);
	if (!st->dec.dic) { LzmaDec_FreeProbs(&st->dec, &g_alloc); free(st); return NULL; }
	st->dec.dicBufSize = w;
	LzmaDec_InitDicAndState(&st->dec, 1, 1);
	if (isDict) {
		// le codeur avait tout le dictionnaire dans sa fenetre, mais ne remonte qu'a dicSize : la fin suffit
		const size_t k = dictN < w ? dictN : w;
		memcpy(st->dec.dic, dict + dictN - k, k);
		st->dec.dicPos = k;
		st->dec.processedPos = (UInt32)k;
		if (k >= pr.dicSize)
			st->dec.checkDicSize = pr.dicSize;
		if (k == w)
			st->dec.dicPos = 0;
	}
	st->outPos = st->dec.dicPos;
	st->src = in + head;
	st->srcLeft = n - head;
	st->raw = raw;
	*rawN = raw;
	return st;
}

size_t dcLzmaStreamRead(void *h, uint8_t *out, size_t want, int *err) {
	DcLzmaStream *st = (DcLzmaStream *)h;
	size_t got = 0;
	*err = st->err;
	while (got < want && st->done < st->raw && !st->err) {
		if (st->outPos == st->dec.dicPos) { // tout rendu : decoder la suite
			if (st->dec.dicPos == st->dec.dicBufSize)
				st->dec.dicPos = st->outPos = 0;
			SizeT lim = st->dec.dicBufSize;
			const size_t left = st->raw - st->done;
			if (lim - st->dec.dicPos > left) lim = st->dec.dicPos + left;
			SizeT inLen = st->srcLeft;
			ELzmaStatus status;
			const SizeT before = st->dec.dicPos;
			if (LzmaDec_DecodeToDic(&st->dec, lim, st->src, &inLen, LZMA_FINISH_ANY, &status) != SZ_OK) { st->err = 1; break; }
			st->src += inLen;
			st->srcLeft -= inLen;
			if (st->dec.dicPos == before) { st->err = 1; break; } // plus rien : flux tronque
		}
		size_t k = st->dec.dicPos - st->outPos;
		if (k > want - got) k = want - got;
		memcpy(out + got, st->dec.dic + st->outPos, k);
		st->outPos += k;
		st->done += k;
		got += k;
	}
	*err = st->err;
	return got;
}

void dcLzmaStreamClose(void *h) {
	DcLzmaStream *st = (DcLzmaStream *)h;
	if (!st) return;
	free(st->dec.dic);
	st->dec.dic = NULL;
	LzmaDec_FreeProbs(&st->dec, &g_alloc);
	free(st);
}
