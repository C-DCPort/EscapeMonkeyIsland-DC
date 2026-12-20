/* WAV PCM 16 bits (mono ou stereo, toute frequence) -> .dca : ADPCM Yamaha 4 bits de l'AICA, 44 100 Hz, joue
 * directement par la puce son de la Dreamcast (flux KOS snd_stream_start_adpcm), sans passer par le processeur.
 *
 *   cc -O2 -o emi_adpcm emi_adpcm.c -lm
 *   ./emi_adpcm entree.wav sortie.dca [gain_db]
 *   ./emi_adpcm -d entree.dca sortie.wav        (decodage, pour ecouter le resultat sur PC)
 *
 * Format .dca (petit-boutiste) : 32 octets d'en-tete
 *   "DCVA", version (1), frequence, voies (1 ou 2), trames, 12 octets nuls
 * puis les donnees, comme les attend snd_adpcm_split de KOS en stereo : un octet par trame, voie gauche dans le
 * quartet haut, voie droite dans le quartet bas ; en mono, deux echantillons par octet, le premier dans le quartet bas.
 * Le flux se termine par ~0,1 s de silence code, pour que la fin de lecture ne claque pas.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OUT_RATE 44100

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return p[0] | p[1] << 8; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

/* Decodeur AICA (comme MAME / Flycast) : l'encodeur simule exactement ce que la puce va reconstruire. */
typedef struct { int cur, step; } Adpcm;
static const int kMul[8] = {1, 3, 5, 7, 9, 11, 13, 15};
static const int kScale[8] = {0x0e6, 0x0e6, 0x0e6, 0x0e6, 0x133, 0x199, 0x200, 0x266};

static int adpcm_apply(Adpcm *s, int nib, int commit) {
	int d = s->step * kMul[nib & 7] / 8;
	int v = (nib & 8) ? s->cur - d : s->cur + d;
	if (v > 32767) v = 32767;
	if (v < -32768) v = -32768;
	if (commit) {
		int st = (s->step * kScale[nib & 7]) >> 8;
		if (st < 0x7f) st = 0x7f;
		if (st > 0x6000) st = 0x6000;
		s->cur = v;
		s->step = st;
	}
	return v;
}

/* Choix du quartet : le meilleur sur deux echantillons (celui-ci + le suivant), pour limiter la derive. */
static int adpcm_encode(Adpcm *s, int x, int next) {
	int best = 0;
	long long be = -1;
	for (int n = 0; n < 16; n++) {
		Adpcm t = *s;
		int v = adpcm_apply(&t, n, 1);
		long long e = (long long)(v - x) * (v - x);
		/* meilleur deuxieme pas possible depuis l'etat t */
		long long e2 = -1;
		for (int m = 0; m < 16; m++) {
			Adpcm u = t;
			int w = adpcm_apply(&u, m, 0);
			long long f = (long long)(w - next) * (w - next);
			if (e2 < 0 || f < e2) e2 = f;
		}
		e += e2 / 2;
		if (be < 0 || e < be) { be = e; best = n; }
	}
	adpcm_apply(s, best, 1);
	return best;
}

/* Reechantillonnage (sinc fenetre de Kaiser, 32 zeros de chaque cote, coupure a 0,95 x Nyquist de sortie). */
static double bessel_i0(double x) {
	double s = 1, t = 1;
	for (int k = 1; k < 30; k++) { t *= (x / (2 * k)) * (x / (2 * k)); s += t; }
	return s;
}

static float *resample(const float *in, long n, int rin, long *nout) {
	if (rin == OUT_RATE) {
		float *o = malloc(n * sizeof *o);
		memcpy(o, in, n * sizeof *o);
		*nout = n;
		return o;
	}
	const double ratio = (double)OUT_RATE / rin;
	const double fc = 0.95 * (ratio < 1 ? ratio : 1) * 0.5; /* en cycles par echantillon d'entree */
	const int half = (int)ceil(32 / (2 * fc));
	const double beta = 8.0, i0b = bessel_i0(beta);
	/* noyau tabule : kSub pas par echantillon d'entree, interpolation lineaire */
	enum { kSub = 1024 };
	const long nk = (long)half * kSub + 2;
	float *k = malloc(nk * sizeof *k);
	for (long i = 0; i < nk; i++) {
		double x = (double)i / kSub, r = x / half;
		if (r >= 1) { k[i] = 0; continue; }
		double s = (x == 0) ? 2 * fc : sin(2 * M_PI * fc * x) / (M_PI * x);
		k[i] = (float)(s * bessel_i0(beta * sqrt(1 - r * r)) / i0b);
	}
	long m = (long)floor(n * ratio);
	float *o = malloc(m * sizeof *o);
	for (long j = 0; j < m; j++) {
		double t = j / ratio;
		long c = (long)floor(t);
		double acc = 0;
		for (long i = c - half + 1; i <= c + half; i++) {
			if (i < 0 || i >= n) continue;
			double x = fabs(t - i) * kSub;
			long xi = (long)x;
			if (xi + 1 >= nk) continue;
			double fr = x - xi;
			acc += in[i] * (k[xi] + (k[xi + 1] - k[xi]) * fr);
		}
		o[j] = (float)acc;
	}
	free(k);
	*nout = m;
	return o;
}

/* -d : .dca -> WAV (decodeur AICA simule), pour ecouter le resultat sur PC */
static int decode(const char *in, const char *outp) {
	FILE *f = fopen(in, "rb");
	if (!f) { perror(in); return 1; }
	fseek(f, 0, SEEK_END);
	long sz = ftell(f);
	fseek(f, 0, SEEK_SET);
	uint8_t *d = malloc(sz);
	if (fread(d, 1, sz, f) != (size_t)sz || sz < 32 || memcmp(d, "DCVA", 4)) { fprintf(stderr, "pas un .dca\n"); return 1; }
	fclose(f);
	const uint32_t rate = rd32(d + 8), ch = rd32(d + 12), frames = rd32(d + 16);
	int16_t *pcm = malloc((size_t)frames * ch * 2);
	Adpcm st[2] = {{0, 0x7f}, {0, 0x7f}};
	for (uint32_t i = 0; i < frames; i++)
		for (uint32_t c = 0; c < ch; c++) {
			int nib = ch == 2 ? (c == 0 ? d[32 + i] >> 4 : d[32 + i] & 15) : ((i & 1) ? d[32 + i / 2] >> 4 : d[32 + i / 2] & 15);
			pcm[i * ch + c] = (int16_t)adpcm_apply(&st[c], nib, 1);
		}
	uint8_t h[44];
	memcpy(h, "RIFF", 4); wr32(h + 4, 36 + frames * ch * 2); memcpy(h + 8, "WAVEfmt ", 8); wr32(h + 16, 16);
	h[20] = 1; h[21] = 0; h[22] = ch; h[23] = 0; wr32(h + 24, rate); wr32(h + 28, rate * ch * 2);
	h[32] = ch * 2; h[33] = 0; h[34] = 16; h[35] = 0; memcpy(h + 36, "data", 4); wr32(h + 40, frames * ch * 2);
	f = fopen(outp, "wb");
	if (!f) { perror(outp); return 1; }
	fwrite(h, 1, 44, f);
	fwrite(pcm, 2, (size_t)frames * ch, f); /* PC petit-boutiste */
	fclose(f);
	printf("%s : %u trames a %u Hz, %u voie(s)\n", outp, frames, rate, ch);
	return 0;
}

int main(int argc, char **argv) {
	if (argc == 4 && !strcmp(argv[1], "-d")) return decode(argv[2], argv[3]);
	if (argc < 3) { fprintf(stderr, "usage : %s entree.wav sortie.dca [gain_db]   |   %s -d entree.dca sortie.wav\n", argv[0], argv[0]); return 1; }
	const double gain = argc > 3 ? pow(10, atof(argv[3]) / 20) : 1.0;
	FILE *f = fopen(argv[1], "rb");
	if (!f) { perror(argv[1]); return 1; }
	fseek(f, 0, SEEK_END);
	long sz = ftell(f);
	fseek(f, 0, SEEK_SET);
	uint8_t *w = malloc(sz);
	if (fread(w, 1, sz, f) != (size_t)sz) { fprintf(stderr, "lecture incomplete\n"); return 1; }
	fclose(f);
	if (sz < 12 || memcmp(w, "RIFF", 4) || memcmp(w + 8, "WAVE", 4)) { fprintf(stderr, "pas un WAV\n"); return 1; }
	int ch = 0, rate = 0, bits = 0;
	const uint8_t *data = NULL;
	long dlen = 0;
	for (long p = 12; p + 8 <= sz;) {
		uint32_t len = rd32(w + p + 4);
		if (!memcmp(w + p, "fmt ", 4)) { ch = rd16(w + p + 10); rate = rd32(w + p + 12); bits = rd16(w + p + 22); }
		else if (!memcmp(w + p, "data", 4)) { data = w + p + 8; dlen = len; if (p + 8 + dlen > sz) dlen = sz - p - 8; }
		p += 8 + len + (len & 1);
	}
	if (!data || bits != 16 || ch < 1 || ch > 2) { fprintf(stderr, "WAV PCM 16 bits mono/stereo attendu\n"); return 1; }
	const long n = dlen / (2 * ch);
	float *chan[2] = {NULL, NULL}, *out[2] = {NULL, NULL};
	long m = 0;
	for (int c = 0; c < ch; c++) {
		chan[c] = malloc(n * sizeof(float));
		for (long i = 0; i < n; i++) chan[c][i] = (int16_t)rd16(data + (i * ch + c) * 2) * gain;
		out[c] = resample(chan[c], n, rate, &m);
	}
	/* Le reechantillonnage fait deborder de quelques % les cretes d'un son deja au maximum (oscillations du filtre) :
	   plutot que d'ecreter (claquements), tout le son est baisse juste assez (souvent moins de 1 dB). */
	double peak = 0;
	for (int c = 0; c < ch; c++)
		for (long i = 0; i < m; i++) { double a = fabs(out[c][i]); if (a > peak) peak = a; }
	double autoGain = 1;
	if (peak > 32767) {
		autoGain = 32767 / peak;
		for (int c = 0; c < ch; c++)
			for (long i = 0; i < m; i++) out[c][i] *= autoGain;
	}
	const long tail = OUT_RATE / 10;
	const long frames = m + tail;
	const long bytes = ch == 2 ? frames : (frames + 1) / 2;
	uint8_t *o = calloc(32 + bytes + 32, 1);
	memcpy(o, "DCVA", 4);
	wr32(o + 4, 1);
	wr32(o + 8, OUT_RATE);
	wr32(o + 12, ch);
	wr32(o + 16, frames);
	Adpcm st[2] = {{0, 0x7f}, {0, 0x7f}};
	long clip = 0;
	double err = 0, pow_ = 0;
	for (long i = 0; i < frames; i++) {
		for (int c = 0; c < ch; c++) {
			double v = i < m ? out[c][i] : 0, vn = i + 1 < m ? out[c][i + 1] : 0;
			if (v > 32767 || v < -32768) clip++;
			int x = v > 32767 ? 32767 : v < -32768 ? -32768 : (int)lrint(v);
			int xn = vn > 32767 ? 32767 : vn < -32768 ? -32768 : (int)lrint(vn);
			int nib = adpcm_encode(&st[c], x, xn);
			err += (double)(st[c].cur - x) * (st[c].cur - x);
			pow_ += (double)x * x;
			if (ch == 2) o[32 + i] |= c == 0 ? nib << 4 : nib;
			else o[32 + i / 2] |= (i & 1) ? nib << 4 : nib;
		}
	}
	f = fopen(argv[2], "wb");
	if (!f) { perror(argv[2]); return 1; }
	fwrite(o, 1, 32 + bytes, f);
	fclose(f);
	printf("%s : %ld trames a %d Hz -> %ld a %d Hz, %d voie(s), %.1f s, %ld octets, RSB %.1f dB", argv[2], n, rate,
		frames, OUT_RATE, ch, (double)frames / OUT_RATE, 32 + bytes, err > 0 ? 10 * log10(pow_ / err) : 99.0);
	if (autoGain < 1) printf(", volume baisse de %.2f dB (cretes)", -20 * log10(autoGain));
	if (clip) printf(", %ld echantillons ecretes", clip);
	printf("\n");
	return 0;
}
