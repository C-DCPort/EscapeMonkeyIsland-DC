/* Encodeur VQ du PowerVR2 (Dreamcast) pour tools/emi_animvq.py (patch animvq).
 *
 *   emi_vq <largeur> <hauteur> <format> < pixels RGBA 8 bits (lignes de haut en bas) > fichier .pvq
 *   format : 0 ARGB1555, 1 RGB565, 2 ARGB4444 (PvrTex::Fmt de dc/gfx_pvr/pvr_tex.h)
 *
 * Sortie : en-tete de 32 octets ('PVQ1', largeur et hauteur en uint16, format, alpha, zeros), puis les donnees telles
 * qu'en VRAM : dictionnaire de 256 entrees de 4 texels 16 bits (2 Ko), puis un octet d'indice par bloc 2x2.
 * Texels d'une entree et indices en ordre twiddled (comme PvrTex::twiddleIndex : bit de y en poids faible) :
 * (x0,y0) (x0,y1) (x1,y0) (x1,y1). Indices : meme decoupage en carres que PvrTex::twiddleTables.
 *
 * Pixels d'abord ramenes au format 16 bits comme le fait GfxPVR::createTexture (troncature) : une texture de 256
 * blocs distincts au plus est rendue a l'identique. Sinon k-moyennes (initialisation k-means++ deterministe).
 * Sortie de controle sur stderr : "blocs N distincts D erreur quadratique moyenne E".
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define K 256
#define D 16

static int g_fmt;

/* pixel 8 bits -> 16 bits comme dc/gfx_pvr/pvr_tex.h (troncature) */
static uint16_t pack_trunc(const uint8_t *p) {
	if (g_fmt == 1) return (uint16_t)(((p[0] >> 3) << 11) | ((p[1] >> 2) << 5) | (p[2] >> 3));
	if (g_fmt == 2) return (uint16_t)(((p[3] >> 4) << 12) | ((p[0] >> 4) << 8) | ((p[1] >> 4) << 4) | (p[2] >> 4));
	return (uint16_t)(((p[3] >= 128) << 15) | ((p[0] >> 3) << 10) | ((p[1] >> 3) << 5) | (p[2] >> 3));
}

/* 16 bits -> composantes 0..255 (R, G, B, A) */
static void unpack(uint16_t v, float *o) {
	int r, g, b, a;
	if (g_fmt == 1) { r = v >> 11; g = (v >> 5) & 63; b = v & 31; o[0] = r * 255.f / 31; o[1] = g * 255.f / 63; o[2] = b * 255.f / 31; o[3] = 255; return; }
	if (g_fmt == 2) { a = v >> 12; r = (v >> 8) & 15; g = (v >> 4) & 15; b = v & 15; o[0] = r * 17.f; o[1] = g * 17.f; o[2] = b * 17.f; o[3] = a * 17.f; return; }
	a = v >> 15; r = (v >> 10) & 31; g = (v >> 5) & 31; b = v & 31;
	o[0] = r * 255.f / 31; o[1] = g * 255.f / 31; o[2] = b * 255.f / 31; o[3] = a ? 255.f : 0.f;
}

static int q(float v, int maxv) { int i = (int)floorf(v * maxv / 255.f + 0.5f); return i < 0 ? 0 : i > maxv ? maxv : i; }

/* centre (composantes 0..255) -> 16 bits, a l'arrondi */
static uint16_t pack_round(const float *c) {
	if (g_fmt == 1) return (uint16_t)((q(c[0], 31) << 11) | (q(c[1], 63) << 5) | q(c[2], 31));
	if (g_fmt == 2) return (uint16_t)((q(c[3], 15) << 12) | (q(c[0], 15) << 8) | (q(c[1], 15) << 4) | q(c[2], 15));
	return (uint16_t)(((c[3] >= 127.5f) << 15) | (q(c[0], 31) << 10) | (q(c[1], 31) << 5) | q(c[2], 31));
}

static uint32_t spread(uint32_t v) {
	v &= 0x3ff;
	v = (v | (v << 8)) & 0x00ff00ff;
	v = (v | (v << 4)) & 0x0f0f0f0f;
	v = (v | (v << 2)) & 0x33333333;
	v = (v | (v << 1)) & 0x55555555;
	return v;
}

/* position twiddled de (x, y) dans une image w x h (puissances de 2), comme PvrTex::twiddleTables */
static uint32_t twid(int x, int y, int w, int h) {
	const int m = w < h ? w : h;
	int sh = 0;
	while ((1 << sh) < m) sh++;
	const uint32_t mm = (uint32_t)m * m;
	uint32_t c = (spread((uint32_t)(x & (m - 1))) << 1) + (w > h ? (uint32_t)(x >> sh) * mm : 0);
	uint32_t r = spread((uint32_t)(y & (m - 1))) + (h > w ? (uint32_t)(y >> sh) * mm : 0);
	return c + r;
}

static float dist(const float *a, const float *b) {
	float s = 0;
	for (int i = 0; i < D; i++) { const float d = a[i] - b[i]; s += d * d; }
	return s;
}

struct P { uint64_t k; int i; };
static int cmp_p(const void *a, const void *b) {
	const uint64_t x = ((const struct P *)a)->k, y = ((const struct P *)b)->k;
	return x < y ? -1 : x > y;
}

static uint32_t g_rng = 12345;
static double rnd01(void) { g_rng = g_rng * 1103515245u + 12345u; return ((g_rng >> 8) & 0xffffff) / 16777216.0; }

int main(int argc, char **argv) {
	if (argc != 4) { fprintf(stderr, "usage : emi_vq largeur hauteur format < rgba > pvq\n"); return 2; }
	const int w = atoi(argv[1]), h = atoi(argv[2]);
	g_fmt = atoi(argv[3]);
	if (w < 8 || h < 8 || w > 1024 || h > 1024 || (w & (w - 1)) || (h & (h - 1)) || g_fmt < 0 || g_fmt > 2) {
		fprintf(stderr, "emi_vq : taille ou format refuse (%dx%d, %d)\n", w, h, g_fmt);
		return 2;
	}
	const size_t npx = (size_t)w * h;
	uint8_t *px = malloc(npx * 4);
	if (!px || fread(px, 4, npx, stdin) != npx) { fprintf(stderr, "emi_vq : pixels incomplets\n"); return 2; }
	const int bw = w / 2, bh = h / 2, nb = bw * bh;
	/* blocs ramenes au format 16 bits (comme la console), puis en composantes */
	uint16_t (*blk16)[4] = malloc(sizeof *blk16 * nb);
	float (*v)[D] = malloc(sizeof *v * nb);
	for (int by = 0; by < bh; by++)
		for (int bx = 0; bx < bw; bx++) {
			const int b = by * bw + bx;
			static const int ox[4] = {0, 0, 1, 1}, oy[4] = {0, 1, 0, 1};
			for (int t = 0; t < 4; t++) {
				const uint8_t *p = px + ((size_t)(2 * by + oy[t]) * w + 2 * bx + ox[t]) * 4;
				blk16[b][t] = pack_trunc(p);
				unpack(blk16[b][t], v[b] + 4 * t);
			}
		}
	uint16_t cb[K][4];
	memset(cb, 0, sizeof cb);
	int *asg = malloc(sizeof(int) * nb);
	/* blocs distincts (tri des valeurs 16 bits) : 256 au plus -> dictionnaire exact */
	int ndist = 0;
	{
		struct P *pr = malloc(sizeof *pr * nb);
		for (int i = 0; i < nb; i++) {
			pr[i].k = (uint64_t)blk16[i][0] | ((uint64_t)blk16[i][1] << 16) | ((uint64_t)blk16[i][2] << 32) | ((uint64_t)blk16[i][3] << 48);
			pr[i].i = i;
		}
		qsort(pr, nb, sizeof *pr, cmp_p);
		for (int i = 0; i < nb; i++) {
			if (i == 0 || pr[i].k != pr[i - 1].k) {
				if (ndist < K) memcpy(cb[ndist], blk16[pr[i].i], 8);
				ndist++;
			}
			asg[pr[i].i] = ndist - 1;
		}
		free(pr);
	}
	double err = 0;
	if (ndist > K) {
		/* k-moyennes : initialisation k-means++ (graine fixe : sortie reproductible) */
		float (*c)[D] = malloc(sizeof *c * K);
		float *dmin = malloc(sizeof(float) * nb);
		int first = (int)(rnd01() * nb);
		memcpy(c[0], v[first], sizeof c[0]);
		for (int i = 0; i < nb; i++) dmin[i] = dist(v[i], c[0]);
		for (int k = 1; k < K; k++) {
			double tot = 0;
			for (int i = 0; i < nb; i++) tot += dmin[i];
			double r = rnd01() * tot;
			int pick = nb - 1;
			for (int i = 0; i < nb; i++) { r -= dmin[i]; if (r <= 0) { pick = i; break; } }
			memcpy(c[k], v[pick], sizeof c[k]);
			for (int i = 0; i < nb; i++) { const float d = dist(v[i], c[k]); if (d < dmin[i]) dmin[i] = d; }
		}
		double (*sum)[D] = malloc(sizeof *sum * K);
		int *cnt = malloc(sizeof(int) * K);
		for (int i = 0; i < nb; i++) asg[i] = -1;
		for (int it = 0; it < 32; it++) {
			int changed = 0;
			for (int i = 0; i < nb; i++) {
				int best = 0;
				float bd = dist(v[i], c[0]);
				for (int k = 1; k < K; k++) {
					float s = 0;
					for (int j = 0; j < D && s < bd; j++) { const float d = v[i][j] - c[k][j]; s += d * d; }
					if (s < bd) { bd = s; best = k; }
				}
				dmin[i] = bd;
				if (asg[i] != best) { asg[i] = best; changed++; }
			}
			/* arret quand moins de 0,05 % des blocs changent (tuiles 256x256 : 16384 blocs, ~2 s par passe sinon) */
			if (changed <= nb / 2000) break;
			memset(sum, 0, sizeof *sum * K);
			memset(cnt, 0, sizeof(int) * K);
			for (int i = 0; i < nb; i++) { cnt[asg[i]]++; for (int j = 0; j < D; j++) sum[asg[i]][j] += v[i][j]; }
			for (int k = 0; k < K; k++) {
				if (cnt[k]) { for (int j = 0; j < D; j++) c[k][j] = (float)(sum[k][j] / cnt[k]); continue; }
				/* centre vide : repris sur le bloc le plus mal represente */
				int worst = 0;
				for (int i = 1; i < nb; i++) if (dmin[i] > dmin[worst]) worst = i;
				memcpy(c[k], v[worst], sizeof c[k]);
				dmin[worst] = 0;
			}
		}
		/* dictionnaire 16 bits a l'arrondi, puis indices recalcules sur les valeurs 16 bits reelles */
		float (*c16)[D] = malloc(sizeof *c16 * K);
		for (int k = 0; k < K; k++)
			for (int t = 0; t < 4; t++) { cb[k][t] = pack_round(c[k] + 4 * t); unpack(cb[k][t], c16[k] + 4 * t); }
		for (int i = 0; i < nb; i++) {
			int best = 0;
			float bd = dist(v[i], c16[0]);
			for (int k = 1; k < K; k++) { const float d = dist(v[i], c16[k]); if (d < bd) { bd = d; best = k; } }
			asg[i] = best;
			err += bd;
		}
		free(c16); free(sum); free(cnt); free(dmin); free(c);
	}
	/* sortie */
	uint8_t hdr[32];
	memset(hdr, 0, sizeof hdr);
	memcpy(hdr, "PVQ1", 4);
	hdr[4] = (uint8_t)(w & 255); hdr[5] = (uint8_t)(w >> 8);
	hdr[6] = (uint8_t)(h & 255); hdr[7] = (uint8_t)(h >> 8);
	hdr[8] = (uint8_t)g_fmt;
	hdr[9] = g_fmt != 1;
	fwrite(hdr, 1, 32, stdout);
	for (int k = 0; k < K; k++)
		for (int t = 0; t < 4; t++) { const uint8_t b2[2] = {(uint8_t)(cb[k][t] & 255), (uint8_t)(cb[k][t] >> 8)}; fwrite(b2, 1, 2, stdout); }
	uint8_t *idx = calloc((size_t)nb, 1);
	for (int by = 0; by < bh; by++)
		for (int bx = 0; bx < bw; bx++) idx[twid(bx, by, bw, bh)] = (uint8_t)asg[by * bw + bx];
	fwrite(idx, 1, (size_t)nb, stdout);
	fprintf(stderr, "blocs %d distincts %d erreur quadratique moyenne %.2f\n", nb, ndist, err / ((double)nb * D));
	free(idx); free(asg); free(v); free(blk16); free(px);
	return 0;
}
