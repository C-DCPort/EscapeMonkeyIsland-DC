/* Conversions de textures pour le PowerVR2 (sans dependance ScummVM/KOS : testable sur PC). */
#ifndef PVR_TEX_H
#define PVR_TEX_H
#include <stdint.h>
#include <stddef.h>

namespace PvrTex {

enum Fmt { ARGB1555 = 0, RGB565 = 1, ARGB4444 = 2 };

// Bits PVR pour pvr_txr_load : octets occupes par une texture w*h
inline size_t bytes(int w, int h) { return (size_t)w * h * 2; }

// Tuile .til 16 bits EMI (A1 B5 G5 R5, R dans les bits bas) -> PVR ARGB1555 (A1 R5 G5 B5)
inline uint16_t abgr1555_to_argb1555(uint16_t v) {
	uint16_t r = v & 31, g = (v >> 5) & 31, b = (v >> 10) & 31, a = (v >> 15) & 1;
	return (uint16_t)((a << 15) | (r << 10) | (g << 5) | b);
}
// Pixel RGBA 8888 (octets R,G,B,A en memoire little-endian : uint32 = A<<24|B<<16|G<<8|R) -> ARGB1555
inline uint16_t rgba8888_to_argb1555(uint32_t p) {
	uint32_t r = p & 255, g = (p >> 8) & 255, b = (p >> 16) & 255, a = p >> 24;
	return (uint16_t)(((a >= 128) << 15) | ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3));
}
// ... -> ARGB4444 (alpha 4 bits, pour les avant-plans avec transparence douce)
inline uint16_t rgba8888_to_argb4444(uint32_t p) {
	uint32_t r = p & 255, g = (p >> 8) & 255, b = (p >> 16) & 255, a = p >> 24;
	return (uint16_t)(((a >> 4) << 12) | ((r >> 4) << 8) | ((g >> 4) << 4) | (b >> 4));
}

// Ordre "twiddled" (Morton) : index = entrelacement des bits de x (impairs) et y (pairs).
// A verifier sur materiel/emulateur : si l'image est transposee, echanger x et y ici.
inline uint32_t spread(uint32_t v) {
	v &= 0x3ff;
	v = (v | (v << 8)) & 0x00ff00ff;
	v = (v | (v << 4)) & 0x0f0f0f0f;
	v = (v | (v << 2)) & 0x33333333;
	v = (v | (v << 1)) & 0x55555555;
	return v;
}
inline uint32_t twiddleIndex(uint32_t x, uint32_t y) { return (spread(x) << 1) | spread(y); }

// Tables de twiddle : col[x] | row[y] = position twiddled du pixel (x, y) d'une texture w x h (puissances de 2,
// <= 1024). La plus longue dimension est decoupee en carres de cote min(w,h), ranges lineairement (decalage du
// carre inclus dans la table de cette dimension). Evite deux "spread" et deux divisions par pixel.
inline void twiddleTables(uint32_t *col, uint32_t *row, int w, int h) {
	const int m = w < h ? w : h;
	int sh = 0;
	while ((1 << sh) < m) sh++;
	const uint32_t mm = (uint32_t)m * (uint32_t)m;
	for (int x = 0; x < w; x++)
		col[x] = (spread((uint32_t)(x & (m - 1))) << 1) + (w > h ? (uint32_t)(x >> sh) * mm : 0);
	for (int y = 0; y < h; y++)
		row[y] = spread((uint32_t)(y & (m - 1))) + (h > w ? (uint32_t)(y >> sh) * mm : 0);
}

// Copie une image carree w=h (puissance de 2) en ordre twiddled. src et dst : w*h uint16.
inline void twiddleSquare16(uint16_t *dst, const uint16_t *src, int w) {
	uint32_t col[1024], row[1024];
	twiddleTables(col, row, w, w);
	for (int y = 0; y < w; y++) {
		const uint32_t ry = row[y];
		const uint16_t *s = src + y * w;
		for (int x = 0; x < w; x++)
			dst[col[x] | ry] = s[x];
	}
}

// RGB 888 (octets R,G,B) -> RGB565
inline uint16_t rgb888_to_rgb565(uint8_t r, uint8_t g, uint8_t b) {
	return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

inline bool isPow2(int v) { return v > 0 && (v & (v - 1)) == 0; }
inline int floorPow2(int v) { int p = 1; while (p * 2 <= v) p *= 2; return p; }

// Puissance de 2 la plus proche (au-dela de 1,5x la puissance inferieure on monte) : 413->512, 364->256, 250->256
inline int nearestPow2(int v) { int p = floorPow2(v); return v * 2 > p * 3 ? p * 2 : p; }

// Plus petite puissance de 2 >= v (au moins mn)
inline int ceilPow2(int v, int mn = 1) { int p = mn; while (p < v) p *= 2; return p; }

// Twiddle rectangulaire (w, h puissances de 2, <= 1024) : la plus longue dimension est decoupee en carres
// de cote min(w,h), ranges lineairement, chacun en ordre Morton.
inline void twiddleRect16(uint16_t *dst, const uint16_t *src, int w, int h) {
	uint32_t col[1024], row[1024];
	twiddleTables(col, row, w, h);
	for (int y = 0; y < h; y++) {
		const uint32_t ry = row[y];
		const uint16_t *s = src + y * w;
		for (int x = 0; x < w; x++)
			dst[col[x] + ry] = s[x];
	}
}

// Image sw x sh (pas sw) copiee en haut a gauche d'une texture twiddled tw x th (deja mise a zero)
inline void twiddlePart16(uint16_t *dst, int tw, int th, const uint16_t *src, int sw, int sh) {
	uint32_t col[1024], row[1024];
	twiddleTables(col, row, tw, th);
	for (int y = 0; y < sh && y < th; y++) {
		const uint32_t ry = row[y];
		const uint16_t *s = src + y * sw;
		for (int x = 0; x < sw && x < tw; x++)
			dst[col[x] + ry] = s[x];
	}
}

// Reechantillonnage au plus proche voisin (16 bits), pour ramener une texture non puissance de 2
// (meme resultat que src[(y*sh/dh)*sw + x*sw/dw], sans division par pixel : colonnes source en table, dw <= 1024)
inline void resizeNearest16(uint16_t *dst, int dw, int dh, const uint16_t *src, int sw, int sh) {
	uint16_t cx[1024];
	for (int x = 0, q = 0, r = 0; x < dw; x++) { // q = x*sw/dw par increments
		cx[x] = (uint16_t)q;
		r += sw;
		while (r >= dw) { r -= dw; q++; }
	}
	for (int y = 0, q = 0, r = 0; y < dh; y++) {
		const uint16_t *s = src + q * sw;
		uint16_t *d = dst + y * dw;
		for (int x = 0; x < dw; x++) d[x] = s[cx[x]];
		r += sh;
		while (r >= dh) { r -= dh; q++; }
	}
}

} // namespace PvrTex
#endif
