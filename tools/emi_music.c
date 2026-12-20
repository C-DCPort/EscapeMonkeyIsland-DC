/* Musique haute qualite (Textures/spago : MP3 44,1 kHz stereo 128 kbit/s) -> ADPCM IMA 22 050 Hz stereo, decode
 * presque gratuitement par la Dreamcast (le MP3 44,1 kHz prenait 15 a 30 % du processeur).
 *
 *   cc -O2 -o emi_music emi_music.c -lm
 *   ./emi_music entree.m4b sortie.m4b
 *   ./emi_music -d converti.m4b sortie.wav     (decodage comme la Dreamcast, pour ecouter sur PC)
 *
 * Entree : fichier musique PC (en-tete RIFF de 44 octets puis MP3). Le MP3 est decode avec minimp3, exactement comme
 * la Dreamcast le decodait (memes echantillons, donc memes reperes de boucle .jmm), puis ramene a 22 050 Hz par le
 * meme filtre demi-bande que le mixeur (audio/mixer.cpp, patch halfrate), centre (aucun decalage temporel).
 * Sortie : les 44 octets RIFF d'origine (lus par MP3Track::parseRIFFHeader), puis
 *   "DCIM", version 1 (16 bits), voies (16 bits), frequence (32), trames par bloc (32), trames (32), 12 octets nuls
 *   blocs de 1024 trames ; par voie : premier echantillon (16 bits), index IMA (8 bits), 0, puis 512 octets
 *   (1023 quartets, echantillons 1..1023, quartet bas d'abord). Chaque bloc se decode seul (recherche exacte).
 * Lu par dc/emi/dc_mp3.cpp (dcMakeMP3Stream reconnait "DCIM").
 */
#define MINIMP3_IMPLEMENTATION
#define MINIMP3_ONLY_MP3
#include "../dc/third_party/minimp3/minimp3.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { FRAMES = 1024, BLOCK_CH = 4 + 512 };

static const int kStep[89] = {7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60,
	66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598,
	658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026,
	4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350,
	22385, 24623, 27086, 29794, 32767};
static const int kIdx[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

/* decodeur IMA de reference (identique a celui de dc_mp3.cpp) */
static void imaStep(int *pred, int *idx, int nib) {
	const int step = kStep[*idx];
	int d = step >> 3;
	if (nib & 1) d += step >> 2;
	if (nib & 2) d += step >> 1;
	if (nib & 4) d += step;
	int p = (nib & 8) ? *pred - d : *pred + d;
	if (p > 32767) p = 32767;
	if (p < -32768) p = -32768;
	*pred = p;
	int i = *idx + kIdx[nib & 7];
	*idx = i < 0 ? 0 : i > 88 ? 88 : i;
}

/* meilleur quartet (recherche exhaustive, avec un coup d'avance) */
static int imaEncode(int *pred, int *idx, int x, int next) {
	int best = 0;
	long long be = -1;
	for (int n = 0; n < 16; n++) {
		int p = *pred, i = *idx;
		imaStep(&p, &i, n);
		long long e = (long long)(p - x) * (p - x);
		long long e2 = -1;
		for (int m = 0; m < 16; m++) {
			int p2 = p, i2 = i;
			imaStep(&p2, &i2, m);
			long long f = (long long)(p2 - next) * (p2 - next);
			if (e2 < 0 || f < e2) e2 = f;
		}
		e += e2 / 2;
		if (be < 0 || e < be) { be = e; best = n; }
	}
	imaStep(pred, idx, best);
	return best;
}

static int decodeToWav(const char *inp, const char *outp) {
	FILE *f = fopen(inp, "rb");
	if (!f) { perror(inp); return 1; }
	fseek(f, 0, SEEK_END);
	long sz = ftell(f);
	fseek(f, 0, SEEK_SET);
	uint8_t *d = malloc(sz);
	if (fread(d, 1, sz, f) != (size_t)sz || sz < 76 || memcmp(d + 44, "DCIM", 4)) { fprintf(stderr, "%s : pas un fichier converti\n", inp); return 1; }
	fclose(f);
	const uint8_t *h = d + 44;
	const int ch = h[6] ? h[6] : 1;
	const uint32_t rate = h[8] | h[9] << 8 | h[10] << 16 | (uint32_t)h[11] << 24;
	const uint32_t total = h[16] | h[17] << 8 | h[18] << 16 | (uint32_t)h[19] << 24;
	const long blkBytes = (long)ch * BLOCK_CH;
	int16_t *pcm = calloc((size_t)total * ch, 2);
	for (uint32_t b = 0; (long)b * FRAMES < (long)total; b++) {
		const uint8_t *blk = d + 76 + b * blkBytes;
		if (blk + blkBytes > d + sz) break;
		for (int c = 0; c < ch; c++) {
			const uint8_t *p = blk + c * BLOCK_CH;
			int pred = (int16_t)(p[0] | p[1] << 8), idx = p[2] > 88 ? 88 : p[2];
			for (int k = 0; k < FRAMES && (long)b * FRAMES + k < (long)total; k++) {
				if (k) imaStep(&pred, &idx, (p[4 + (k - 1) / 2] >> (((k - 1) & 1) * 4)) & 15);
				pcm[((long)b * FRAMES + k) * ch + c] = (int16_t)pred;
			}
		}
	}
	FILE *o = fopen(outp, "wb");
	if (!o) { perror(outp); return 1; }
	const uint32_t data = total * ch * 2;
	uint8_t w[44] = {'R','I','F','F'};
	#define W32(o_, v_) do { w[o_] = (uint8_t)(v_); w[o_+1] = (uint8_t)((v_) >> 8); w[o_+2] = (uint8_t)((v_) >> 16); w[o_+3] = (uint8_t)((v_) >> 24); } while (0)
	W32(4, 36 + data); memcpy(w + 8, "WAVEfmt ", 8); W32(16, 16); w[20] = 1; w[22] = (uint8_t)ch;
	W32(24, rate); W32(28, rate * ch * 2); w[32] = (uint8_t)(ch * 2); w[34] = 16; memcpy(w + 36, "data", 4); W32(40, data);
	fwrite(w, 1, 44, o);
	fwrite(pcm, 2, (size_t)total * ch, o);
	fclose(o);
	printf("%s : %u trames a %u Hz, %d voie(s)\n", outp, total, rate, ch);
	return 0;
}

int main(int argc, char **argv) {
	if (argc == 4 && !strcmp(argv[1], "-d")) return decodeToWav(argv[2], argv[3]);
	if (argc != 3) { fprintf(stderr, "usage : %s entree.m4b sortie.m4b   |   %s -d converti.m4b sortie.wav\n", argv[0], argv[0]); return 1; }
	FILE *f = fopen(argv[1], "rb");
	if (!f) { perror(argv[1]); return 1; }
	fseek(f, 0, SEEK_END);
	long sz = ftell(f);
	fseek(f, 0, SEEK_SET);
	uint8_t *in = malloc(sz);
	if (fread(in, 1, sz, f) != (size_t)sz) { fprintf(stderr, "lecture incomplete\n"); return 1; }
	fclose(f);
	if (sz < 44 || memcmp(in, "RIFF", 4)) { fprintf(stderr, "%s : pas d'en-tete RIFF\n", argv[1]); return 1; }

	/* decodage MP3 complet (comme dc_mp3.cpp : a partir de l'octet 44, octets sans trame sautes) */
	mp3dec_t dec;
	mp3dec_init(&dec);
	mp3dec_frame_info_t info;
	int16_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
	long cap = 1 << 20, n = 0; /* trames */
	int16_t *s = malloc(cap * 2 * sizeof(int16_t));
	int ch = 0, rate = 0;
	long pos = 44;
	while (pos < sz) {
		info.hz = 0;
		const int k = mp3dec_decode_frame(&dec, in + pos, (int)(sz - pos), pcm, &info);
		if (info.frame_bytes <= 0) break;
		pos += info.frame_bytes;
		if (info.hz <= 0 || k <= 0) continue;
		if (!ch) { ch = info.channels; rate = info.hz; }
		if (n + k > cap) { cap *= 2; s = realloc(s, cap * 2 * sizeof(int16_t)); }
		for (int i = 0; i < k; i++) {
			s[2 * (n + i)] = pcm[i * info.channels];
			s[2 * (n + i) + 1] = pcm[i * info.channels + (info.channels == 2)];
		}
		n += k;
	}
	if (!ch) { fprintf(stderr, "%s : aucune trame MP3\n", argv[1]); return 1; }
	const int outCh = ch;
	/* 44,1 kHz -> 22,05 kHz : demi-bande centre ; autre frequence : copie */
	static const int h[12] = {-6, 0, 79, 0, -345, 0, 1031, 0, -2720, 0, 10153, 16384};
	long m;
	int16_t *o;
	int outRate;
	if (rate == 44100) {
		m = n / 2;
		outRate = 22050;
		o = malloc((m + 1) * 2 * sizeof(int16_t));
		for (long k = 0; k < m; k++)
			for (int c = 0; c < 2; c++) {
				const long ctr = 2 * k;
				int64_t acc = (int64_t)h[11] * s[2 * ctr + c];
				for (int j = 0; j < 11; j += 2) {
					const long a = ctr - (11 - j), b = ctr + (11 - j);
					const int xa = a >= 0 ? s[2 * a + c] : 0, xb = b < n ? s[2 * b + c] : 0;
					acc += (int64_t)h[j] * (xa + xb);
				}
				acc = (acc + 16384) >> 15;
				o[2 * k + c] = (int16_t)(acc > 32767 ? 32767 : acc < -32768 ? -32768 : acc);
			}
	} else {
		m = n;
		outRate = rate;
		o = s;
	}
	/* ADPCM IMA par blocs */
	const long nblk = (m + FRAMES - 1) / FRAMES;
	const long blkBytes = (long)outCh * BLOCK_CH;
	uint8_t *out = calloc(44 + 32 + nblk * blkBytes, 1);
	memcpy(out, in, 44);
	uint8_t *hd = out + 44;
	memcpy(hd, "DCIM", 4);
	hd[4] = 1; hd[5] = 0;
	hd[6] = (uint8_t)outCh; hd[7] = 0;
	for (int i = 0; i < 4; i++) {
		hd[8 + i] = (uint8_t)(outRate >> (8 * i));
		hd[12 + i] = (uint8_t)(FRAMES >> (8 * i));
		hd[16 + i] = (uint8_t)(m >> (8 * i));
	}
	double err = 0, pw = 0;
	for (long b = 0; b < nblk; b++) {
		uint8_t *blk = out + 44 + 32 + b * blkBytes;
		for (int c = 0; c < outCh; c++) {
			uint8_t *p = blk + c * BLOCK_CH;
			const long f0 = b * FRAMES;
			int pred = o[2 * f0 + c], idx = 0;
			/* index de depart : celui qui convient a l'ecart moyen du debut du bloc */
			{
				int d = 0;
				for (int k = 1; k < 16 && f0 + k < m; k++) d += abs(o[2 * (f0 + k) + c] - o[2 * (f0 + k - 1) + c]);
				d /= 15;
				while (idx < 88 && kStep[idx] < d) idx++;
			}
			p[0] = (uint8_t)pred; p[1] = (uint8_t)(pred >> 8); p[2] = (uint8_t)idx; p[3] = 0;
			for (int k = 1; k < FRAMES; k++) {
				const long fi = f0 + k;
				const int x = fi < m ? o[2 * fi + c] : 0, xn = fi + 1 < m ? o[2 * (fi + 1) + c] : x;
				const int nib = imaEncode(&pred, &idx, x, xn);
				p[4 + (k - 1) / 2] |= (uint8_t)((k - 1) & 1 ? nib << 4 : nib);
				if (fi < m) { err += (double)(pred - x) * (pred - x); pw += (double)x * x; }
			}
		}
	}
	f = fopen(argv[2], "wb");
	if (!f) { perror(argv[2]); return 1; }
	fwrite(out, 1, 44 + 32 + nblk * blkBytes, f);
	fclose(f);
	printf("%s : MP3 %d Hz %d voie(s) %.1f s -> IMA %d Hz, %ld -> %ld octets, RSB %.1f dB\n", argv[2], rate, ch,
		(double)n / rate, outRate, sz, 44 + 32 + nblk * blkBytes, err > 0 ? 10 * log10(pw / err) : 99.0);
	return 0;
}
