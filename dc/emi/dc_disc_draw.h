// Avertissement du debut (dcDisclaimer, dc_vmu.cpp) : ecran anime, different de celui du VMU.
// Fond dcdisc.bin (tools/emi_disclaimer.py) : le singe a la longue-vue du generique, panneau sombre borde d'or,
// deux torches. Anime ici : l'oeil du singe (l'iris suit le texte, la paupiere cligne), les flammes des torches,
// une meche qui brule le long du panneau (les 15 s avant le depart tout seul), des scintillements sur la
// longue-vue, le texte qui s'ecrit comme une replique. Chaque zone animee est composee dans un petit tampon a
// part puis recopiee d'un bloc dans l'image affichee (pas de scintillement). Le tampon "base" garde le fond et
// le texte deja ecrit ; tout est fonction du temps t (ms) : le meme code sert a l'apercu sur le PC
// (tools/tests/gate_preview.cpp, etat 10).
#pragma once
#include <stdint.h>
#include <string.h>
#include "dc_gate_draw.h"

typedef void (*DcDiscText)(uint16_t *fb, int x, int y, uint16_t fg, const char *s); // police 12x24, 640 de large

struct DcDiscSpr { int w, h; const uint16_t *c; const uint8_t *a; };

enum { kDcDiscTorch = 0, kDcDiscFuse = 16, kDcDiscTwinkle = 24, kDcDiscIris = 29, kDcDiscSprites = 30 };
static const int kDcDiscFuseMs = 15000; // la meche est brulee : depart tout seul

struct DcDisc {
	const uint16_t *bg;
	int px, py, pw, ph;       // panneau
	int ex, ey, ew, eh;       // oeil
	int icx, icy, ir;         // centre de l'iris dans le fond, rayon du morceau
	uint16_t lid, edge;       // paupiere, bord de paupiere
	int lidTop, lidBot;       // lignes du masque de l'oeil ou il y a du blanc
	const uint8_t *mask;
	DcDiscSpr spr[kDcDiscSprites];
};

static inline uint16_t dcDiscRd(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

// buf : contenu de dcdisc.bin (garde tel quel, les pointeurs y renvoient ; aligne sur 2)
static bool dcDiscParse(DcDisc *d, const uint8_t *buf, size_t len) {
	if (len < 40 || memcmp(buf, "EMIDISC1", 8)) return false;
	uint16_t h[16];
	for (int k = 0; k < 16; k++) h[k] = dcDiscRd(buf + 8 + 2 * k);
	if (h[0] != 640 || h[1] != 480 || h[14] != kDcDiscSprites) return false;
	d->px = h[2]; d->py = h[3]; d->pw = h[4]; d->ph = h[5];
	d->ex = h[6]; d->ey = h[7]; d->ew = h[8]; d->eh = h[9];
	d->icx = h[10]; d->icy = h[11]; d->lid = h[12]; d->edge = h[13]; d->ir = h[15];
	size_t p = 40;
	d->bg = (const uint16_t *)(buf + p); p += 640 * 480 * 2;
	d->mask = buf + p; p += (d->ew * d->eh + 1) & ~1;
	if (p > len) return false;
	for (int i = 0; i < kDcDiscSprites; i++) {
		if (p + 4 > len) return false;
		DcDiscSpr &s = d->spr[i];
		s.w = dcDiscRd(buf + p); s.h = dcDiscRd(buf + p + 2); p += 4;
		s.c = (const uint16_t *)(buf + p); p += s.w * s.h * 2;
		s.a = buf + p; p += (s.w * s.h + 1) & ~1;
		if (p > len) return false;
	}
	d->lidTop = d->eh; d->lidBot = 0;
	for (int j = 0; j < d->eh; j++)
		for (int i = 0; i < d->ew; i++)
			if (d->mask[j * d->ew + i]) { if (j < d->lidTop) d->lidTop = j; d->lidBot = j; }
	return true;
}

// --- petite toile : une zone de l'ecran composee a part
struct DcDiscCv { uint16_t *p; int x, y, w, h; };
static uint16_t g_dcDiscScratch[640 * 48];

static inline DcDiscCv dcDiscCv(const uint16_t *base, int x, int y, int w, int h) {
	if (x < 0) w += x, x = 0;
	if (y < 0) h += y, y = 0;
	if (x + w > 640) w = 640 - x;
	if (y + h > 480) h = 480 - y;
	if (w * h > 640 * 48) h = 640 * 48 / w;
	DcDiscCv c = {g_dcDiscScratch, x, y, w, h};
	for (int j = 0; j < h; j++) memcpy(c.p + j * w, base + (y + j) * 640 + x, w * 2);
	return c;
}
// Copie vers la VRAM par mots de 16 bits : memcpy, sur une destination alignee sur 2 et non 4 (x impair), commence
// par des ecritures d'un octet, que la VRAM de la vraie console ne prend pas (Flycast oui) : trait bleu vertical au
// bord gauche de la zone de l'oeil (journal du 05/12, console seulement).
static inline void dcDiscCopy16(uint16_t *dst, const uint16_t *src, int n) {
	volatile uint16_t *d = dst;
	for (int i = 0; i < n; i++) d[i] = src[i];
}
static inline void dcDiscFlush(const DcDiscCv &c, uint16_t *fb) {
	for (int j = 0; j < c.h; j++) dcDiscCopy16(fb + (c.y + j) * 640 + c.x, c.p + j * c.w, c.w);
}
static inline uint16_t dcDiscMix(uint16_t o, uint16_t n, int a) { // a 0..256
	const int r = (o >> 11) + ((((n >> 11) - (o >> 11)) * a) >> 8);
	const int g = ((o >> 5) & 63) + (((((n >> 5) & 63) - ((o >> 5) & 63)) * a) >> 8);
	const int b = (o & 31) + ((((n & 31) - (o & 31)) * a) >> 8);
	return (uint16_t)((r << 11) | (g << 5) | b);
}
static inline uint16_t dcDiscAdd(uint16_t o, uint16_t n, int a) { // o + n * a / 256, sature
	int r = (o >> 11) + (((n >> 11) * a) >> 8), g = ((o >> 5) & 63) + ((((n >> 5) & 63) * a) >> 8), b = (o & 31) + (((n & 31) * a) >> 8);
	r = r > 31 ? 31 : r; g = g > 63 ? 63 : g; b = b > 31 ? 31 : b;
	return (uint16_t)((r << 11) | (g << 5) | b);
}
static inline void dcDiscPut(DcDiscCv &c, int x, int y, uint16_t v, int a = 256) {
	x -= c.x; y -= c.y;
	if (x < 0 || y < 0 || x >= c.w || y >= c.h) return;
	uint16_t &o = c.p[y * c.w + x];
	o = a >= 256 ? v : dcDiscMix(o, v, a);
}
// morceau pose en (x, y) ; add : lumiere ajoutee (etincelles, scintillements) ; gain 256 = opacite du fichier
// sc : agrandissement entier (point par point)
static void dcDiscSprite(DcDiscCv &c, const DcDiscSpr &s, int x, int y, bool add, int gain = 256, int sc = 1) {
	for (int j = 0; j < s.h * sc; j++) {
		const int yy = y + j - c.y;
		if (yy < 0 || yy >= c.h) continue;
		for (int i = 0; i < s.w * sc; i++) {
			const int xx = x + i - c.x;
			if (xx < 0 || xx >= c.w) continue;
			const int k = (j / sc) * s.w + i / sc;
			const int a = (s.a[k] * gain) >> 8;
			if (!a) continue;
			uint16_t &o = c.p[yy * c.w + xx];
			o = add ? dcDiscAdd(o, s.c[k], a > 256 ? 256 : a) : dcDiscMix(o, s.c[k], a >= 255 ? 256 : a);
		}
	}
}

// --- l'oeil : regard qui suit le texte et coups d'oeil, clignements (boucle de 7 s ; ouverture au debut)
static inline int dcDiscEase(int a, int b, int t, int n) { // t de 0 a n, debut et fin adoucis
	const int u = t * 256 / n, s = u * u * (768 - 2 * u) >> 16; // 3u^2 - 2u^3, sur 256
	return a + (((b - a) * s) >> 8);
}
static void dcDiscGaze(int t, int *dx, int *dy, int *lid) {
	static const short kKeys[][3] = { // temps, dx, dy : lit le panneau de gauche a droite, regarde le joueur, a droite
		{0, 0, 0}, {700, -6, 4}, {1900, -2, 4}, {2900, 5, 4}, {3700, 5, 3}, {4300, 0, 0}, {5200, 7, -2}, {6100, 7, -2}, {6600, 0, 0}, {7000, 0, 0}};
	const int u = t % 7000;
	int k = 0;
	while (kKeys[k + 1][0] <= u) k++;
	*dx = dcDiscEase(kKeys[k][1], kKeys[k + 1][1], u - kKeys[k][0], kKeys[k + 1][0] - kKeys[k][0]);
	*dy = dcDiscEase(kKeys[k][2], kKeys[k + 1][2], u - kKeys[k][0], kKeys[k + 1][0] - kKeys[k][0]);
	// paupiere 0..256 : se leve au debut, clignements a 2,4 s et 5,6 s de chaque boucle (220 ms)
	int l = 0;
	if (t < 700) l = t < 350 ? 256 : 256 - (t - 350) * 256 / 350;
	static const short kBlinks[2] = {2400, 5600};
	for (int b = 0; b < 2; b++) {
		const int v = u - kBlinks[b];
		if (v >= 0 && v < 220) l = 256 - (v < 110 ? 110 - v : v - 110) * 256 / 110;
	}
	*lid = l;
}
static void dcDiscEye(const DcDisc &d, const uint16_t *base, uint16_t *fb, int t) {
	int dx, dy, lid;
	dcDiscGaze(t, &dx, &dy, &lid);
	DcDiscCv c = dcDiscCv(base, d.ex, d.ey, d.ew, d.eh);
	const DcDiscSpr &s = d.spr[kDcDiscIris];
	const int ox = d.icx + dx - d.ir, oy = d.icy + dy - d.ir;
	for (int j = 0; j < s.h; j++)
		for (int i = 0; i < s.w; i++) {
			const int x = ox + i, y = oy + j, mi = x - d.ex, mj = y - d.ey;
			if (mi < 0 || mj < 0 || mi >= d.ew || mj >= d.eh) continue;
			const int a = (s.a[j * s.w + i] * d.mask[mj * d.ew + mi]) >> 8;
			if (a) dcDiscPut(c, x, y, s.c[j * s.w + i], a >= 254 ? 256 : a);
		}
	if (lid > 0) {
		const int ly = d.lidTop + ((d.lidBot - d.lidTop + 3) * lid >> 8); // bas de la paupiere
		for (int j = d.lidTop - 2; j < ly + 2 && j < d.eh; j++)
			for (int i = 0; i < d.ew; i++) {
				const int m = d.mask[j * d.ew + i] ? d.mask[j * d.ew + i] : (j >= 0 && j + 2 < d.eh && d.mask[(j + 2) * d.ew + i] ? 120 : 0);
				if (!m || j < 0) continue;
				// paupiere plus sombre vers son bord (arrondi), trait de cils en bas
				const uint16_t col = j >= ly - 2 ? d.edge : dcDiscMix(d.lid, d.edge, (j - d.lidTop + 2) * 110 / (ly - d.lidTop + 3));
				dcDiscPut(c, d.ex + i, d.ey + j, col, m >= 250 ? 256 : m);
			}
	}
	dcDiscFlush(c, fb);
}

// --- torches, scintillements, meche
static void dcDiscTorches(const DcDisc &d, const uint16_t *base, uint16_t *fb, int t) {
	const int xs[2] = {d.px + 14, d.px + d.pw - 14};
	for (int k = 0; k < 2; k++) {
		const DcDiscSpr &s0 = d.spr[kDcDiscTorch];
		const int x = xs[k] - s0.w / 2, y = d.py - 40 - s0.h;
		DcDiscCv c = dcDiscCv(base, x, y, s0.w, s0.h);
		dcDiscSprite(c, d.spr[kDcDiscTorch + (t / 55 + k * 7) % 16], x, y, false);
		dcDiscFlush(c, fb);
	}
}
static const short kDcDiscTwinkles[][3] = {{236, 104, 0}, {333, 146, 900}, {118, 78, 1700}, {566, 34, 2500}}; // x, y, decalage
static void dcDiscTwinkle(const DcDisc &d, const uint16_t *base, uint16_t *fb, int t) {
	for (const auto &w : kDcDiscTwinkles) {
		const int u = (t + w[2]) % 3200; // 5 images a l'aller et au retour en 600 ms, puis rien
		const int f = u < 600 ? (u < 300 ? u / 60 : (599 - u) / 60) : -1;
		DcDiscCv c = dcDiscCv(base, w[0] - 16, w[1] - 16, 32, 32);
		if (f >= 0) dcDiscSprite(c, d.spr[kDcDiscTwinkle + f], w[0] - 16, w[1] - 16, true);
		dcDiscFlush(c, fb);
	}
}
static void dcDiscFuse(const DcDisc &d, const uint16_t *base, uint16_t *fb, int t) {
	const int x0 = d.px + 40, x1 = d.px + d.pw - 40;
	if (t > kDcDiscFuseMs) t = kDcDiscFuseMs;
	const int tip = x0 + (x1 - x0) * t / kDcDiscFuseMs;
	static const int8_t kSag[16] = {0, 0, 1, 1, 1, 1, 0, 0, 0, -1, -1, -1, -1, -1, 0, 0};
	const int cy = d.py - 4;
	DcDiscCv c = dcDiscCv(base, x0 - 32, cy - 30, x1 - x0 + 64, 44);
	for (int x = x0; x <= x1; x++) {
		const int y = cy + kSag[(x / 6) & 15];
		if (x >= tip) { // corde torsadee
			for (int j = -3; j <= 1; j++) {
				const bool hi = ((x + 2 * j + 12) / 3) & 1;
				const int sh = j == -3 ? 36 : j == 1 ? -40 : j == 0 ? -16 : 0;
				dcDiscPut(c, x, y + j, hi ? dcGateRgb(206 + sh, 168 + sh, 108 + sh) : dcGateRgb(132 + sh, 94 + sh, 54 + sh));
			}
		} else { // cendre, encore rouge pres de la flamme
			const int k = tip - x;
			const uint16_t ash = dcGateRgb(58, 50, 46);
			const uint16_t hot = k < 4 ? dcGateRgb(255, 200, 90) : k < 30 ? dcGateRgb(255 - k * 4, 90 - k * 2, 30) : ash;
			for (int j = -2; j <= 0; j++) dcDiscPut(c, x, y + j, hot);
		}
	}
	if (t < kDcDiscFuseMs) { // lueur qui vacille et etincelles qui crepitent sur le bout de la meche
		const int ty = cy + kSag[(tip / 6) & 15] - 1, rr = 16 + ((t / 70) * 7 % 5);
		for (int j = -rr; j <= rr; j++)
			for (int i = -rr; i <= rr; i++) {
				const int q = i * i + j * j;
				const int xx = tip + i - c.x, yy = ty + j - c.y;
				if (q < rr * rr && xx >= 0 && yy >= 0 && xx < c.w && yy < c.h)
					c.p[yy * c.w + xx] = dcDiscAdd(c.p[yy * c.w + xx], dcGateRgb(255, 130, 30), 190 - q * 190 / (rr * rr));
			}
		const DcDiscSpr &s = d.spr[kDcDiscFuse + (t / 45) % 8];
		dcDiscSprite(c, s, tip - s.w, ty - s.h, true, 400, 2);
	}
	dcDiscFlush(c, fb);
}

static void dcDiscAnimate(const DcDisc &d, const uint16_t *base, uint16_t *fb, int t) {
	dcDiscTorches(d, base, fb, t);
	dcDiscTwinkle(d, base, fb, t);
	dcDiscFuse(d, base, fb, t);
	dcDiscEye(d, base, fb, t);
}

static inline int dcDiscTyped(int t) { return t < 300 ? 0 : (t - 300) * 9 / 100; } // 90 lettres par seconde

// --- texte : titre en or, lignes couleur ivoire, ecrits lettre par lettre (caracteres [from, to) de la suite
// titre + lignes), ombre noire d'un point pour la tele
static int dcDiscTotal(const char *title, const char *const *lines, int n) {
	int k = (int)strlen(title);
	for (int i = 0; i < n; i++) k += (int)strlen(lines[i]);
	return k;
}
static void dcDiscChars(const DcDisc &d, uint16_t *dst, DcDiscText txt, const char *title, const char *const *lines, int n, int from, int to) {
	int k = 0;
	for (int r = -1; r < n; r++) {
		const char *s = r < 0 ? title : lines[r];
		const int len = (int)strlen(s), x0 = 320 - len * 6, y = r < 0 ? d.py + 14 : d.py + 58 + r * 25;
		const uint16_t fg = r < 0 ? dcGateRgb(255, 206, 84) : dcGateRgb(238, 228, 206);
		for (int i = 0; i < len; i++, k++) {
			if (k < from || k >= to || s[i] == ' ') continue;
			const char ch[2] = {s[i], 0};
			txt(dst, x0 + i * 12 + 1, y + 1, 0, ch);
			txt(dst, x0 + i * 12, y, fg, ch);
		}
	}
}
// invite qui clignote en bas du panneau ; state 0 cachee, 1 allumee, 2 attenuee
static void dcDiscPrompt(const DcDisc &d, const uint16_t *base, uint16_t *fb, DcDiscText txt, const char *prompt, int state) {
	const int y = d.py + 182;
	for (int j = y - 1; j < y + 25; j++) dcDiscCopy16(fb + j * 640 + d.px + 8, base + j * 640 + d.px + 8, d.pw - 16);
	if (!state) return;
	const int x = 320 - (int)strlen(prompt) * 6;
	if (state == 1) txt(fb, x + 1, y + 1, 0, prompt);
	txt(fb, x, y, state == 1 ? dcGateRgb(255, 214, 80) : dcGateRgb(150, 118, 52), prompt);
}
