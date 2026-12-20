// Ecran d'avertissement du VMU (dcVmuGate, dc_vmu.cpp) : dessin dans le tampon d'image 640x480 RGB565, avant le PVR.
// Nuit en mer (degrade, etoiles, vagues), pavillon pirate, parchemin encadre de bois et d'or, texte centre.
// Partage avec tools/tests/gate_preview.cpp (apercu en PNG sur le PC, police du BIOS imitee).
#pragma once
#include <stdint.h>
#include <string.h>

// 02/12 soir : fond fait avec les images du jeu PS2 (plage de sable, logo, tete de mort, coffre, carte au tresor,
// vagues), dcgate.bin a la racine des donnees du disque (tools/emi_gate.py, build.sh). Absent : dessin ci-dessous.
static const uint16_t *g_dcGateBg = 0;
static int g_dcGatePanel[4] = {34, 150, 572, 232}; // x, y, largeur, hauteur du papier

typedef void (*DcGateText)(uint16_t *fb, int x, int y, uint16_t fg, const char *s); // police 12x24, fond transparent

static inline uint16_t dcGateRgb(int r, int g, int b) {
	r = r < 0 ? 0 : r > 255 ? 255 : r; g = g < 0 ? 0 : g > 255 ? 255 : g; b = b < 0 ? 0 : b > 255 ? 255 : b;
	return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

static inline void dcGateRect(uint16_t *fb, int x, int y, int w, int h, uint16_t c) {
	for (int j = y; j < y + h; j++)
		for (int i = x; i < x + w; i++)
			if (i >= 0 && i < 640 && j >= 0 && j < 480) fb[j * 640 + i] = c;
}

static inline int dcGateLen(const char *s) { return (int)strlen(s); } // ISO-8859-1 : un octet par caractere

static inline void dcGateCenter(uint16_t *fb, DcGateText txt, int y, uint16_t fg, const char *s) {
	txt(fb, 320 - dcGateLen(s) * 6, y, fg, s);
}

// Pavillon : tete de mort et tibias croises, 26 x 26, mis a l'echelle
static void dcGateSkull(uint16_t *fb, int cx, int y0, int sc) {
	static const char *const kSkull[] = {
		"..........######..........",
		"........##########........",
		".......############.......",
		"......##############......",
		"......##############......",
		"......###...##...###......",
		"......##....##....##......",
		"......###...##...###......",
		".......#####..#####.......",
		"........####..####........",
		".........########.........",
		".........#.#.##.#.........",
		".........########.........",
		"##......................##",
		"###....................###",
		".####................####.",
		"...####............####...",
		".....####........####.....",
		".......####....####.......",
		".........########.........",
		".......####....####.......",
		".....####........####.....",
		"...####............####...",
		".####................####.",
		"###....................###",
		"##......................##",
	};
	const uint16_t bone = dcGateRgb(236, 226, 196), shade = dcGateRgb(170, 158, 132), dark = dcGateRgb(2, 4, 12);
	const int w = 26, h = (int)(sizeof kSkull / sizeof kSkull[0]);
	const int x0 = cx - w * sc / 2;
	for (int j = 0; j < h; j++)
		for (int i = 0; i < w; i++)
			if (kSkull[j][i] == '#') dcGateRect(fb, x0 + i * sc + 2, y0 + j * sc + 2, sc, sc, dark); // ombre
	for (int j = 0; j < h; j++)
		for (int i = 0; i < w; i++)
			if (kSkull[j][i] == '#') {
				dcGateRect(fb, x0 + i * sc, y0 + j * sc, sc, sc, bone);
				if (j + 1 >= h || kSkull[j + 1][i] != '#') dcGateRect(fb, x0 + i * sc, y0 + j * sc + sc - 1, sc, 1, shade);
			}
}

// Ciel degrade (lignes y0 a y1 exclue)
static void dcGateSky(uint16_t *fb, int y0, int y1) {
	for (int y = y0; y < y1; y++) {
		const int t = y * 256 / 480;
		const uint16_t c = dcGateRgb(6 + (14 * t >> 8), 10 + (30 * t >> 8), 28 + (50 * t >> 8));
		for (int x = 0; x < 640; x++) fb[y * 640 + x] = c;
	}
}

// Nuit en mer : ciel degrade, etoiles (moitie haute), vagues (en bas)
static void dcGateBackdrop(uint16_t *fb) {
	dcGateSky(fb, 0, 480);
	uint32_t r = 0x2a5d1e7u;
	for (int k = 0; k < 90; k++) {
		r = r * 1103515245u + 12345u; const int x = (int)(r >> 8) % 640;
		r = r * 1103515245u + 12345u; const int y = (int)(r >> 8) % 300;
		r = r * 1103515245u + 12345u; const int l = 110 + (int)(r >> 8) % 140;
		fb[y * 640 + x] = dcGateRgb(l, l, l * 9 / 10 + 20);
		if (l > 230 && x > 0 && x < 639 && y > 0) {
			fb[y * 640 + x - 1] = fb[y * 640 + x + 1] = fb[(y - 1) * 640 + x] = fb[(y + 1) * 640 + x] = dcGateRgb(l / 2, l / 2, l / 2 + 20);
		}
	}
	// vagues : rangees de creneaux arrondis, de plus en plus claires vers le bas
	static const int8_t kWave[16] = {0, 2, 3, 5, 6, 7, 7, 8, 8, 7, 7, 6, 5, 3, 2, 0};
	for (int row = 0; row < 3; row++) {
		const int base = 448 + row * 11, off = row * 11;
		const uint16_t crest = dcGateRgb(60 + row * 25, 100 + row * 25, 140 + row * 20);
		const uint16_t body = dcGateRgb(16 + row * 8, 40 + row * 12, 74 + row * 14);
		for (int x = 0; x < 640; x++) {
			const int top = base - kWave[((x + off) / 3) % 16];
			fb[top * 640 + x] = crest;
			for (int y = top + 1; y < 480; y++) fb[y * 640 + x] = body;
		}
	}
}

// Parchemin : cadre de bois, filet d'or, papier plus sombre sur les bords, grain
static void dcGateParchment(uint16_t *fb, int x0, int y0, int w, int h) {
	dcGateRect(fb, x0 + 6, y0 + 6, w, h, dcGateRgb(2, 4, 12)); // ombre portee
	dcGateRect(fb, x0, y0, w, h, dcGateRgb(92, 54, 24));
	dcGateRect(fb, x0 + 1, y0 + 1, w - 2, 1, dcGateRgb(140, 90, 44));
	dcGateRect(fb, x0 + 4, y0 + 4, w - 8, h - 8, dcGateRgb(214, 170, 72));
	const int px = x0 + 6, py = y0 + 6, pw = w - 12, ph = h - 12;
	uint32_t r = 0x51f15e3u;
	for (int j = 0; j < ph; j++)
		for (int i = 0; i < pw; i++) {
			int d = i < j ? i : j;
			if (pw - 1 - i < d) d = pw - 1 - i;
			if (ph - 1 - j < d) d = ph - 1 - j;
			const int e = d >= 14 ? 256 : d * 256 / 14; // 0 au bord, 256 a l'interieur
			r = r * 1103515245u + 12345u;
			const int n = (int)((r >> 16) & 7) - 3;
			fb[(py + j) * 640 + px + i] = dcGateRgb(196 + (44 * e >> 8) + n, 162 + (60 * e >> 8) + n, 104 + (72 * e >> 8) + n);
		}
	// rivets d'or aux coins
	const int cx[2] = {x0 + 2, x0 + w - 6}, cy[2] = {y0 + 2, y0 + h - 6};
	for (int a = 0; a < 2; a++)
		for (int b = 0; b < 2; b++) {
			dcGateRect(fb, cx[a], cy[b], 4, 4, dcGateRgb(250, 214, 110));
			dcGateRect(fb, cx[a] + 2, cy[b] + 2, 2, 2, dcGateRgb(150, 104, 30));
		}
}

// Filet sous le titre : trait brun avec un losange au milieu
static void dcGateRule(uint16_t *fb, int y) {
	const uint16_t c = dcGateRgb(120, 78, 36);
	dcGateRect(fb, 140, y, 160, 1, c);
	dcGateRect(fb, 340, y, 160, 1, c);
	for (int k = 0; k < 6; k++) dcGateRect(fb, 320 - k, y - 5 + k, 2 * k + 1, 1, c), dcGateRect(fb, 320 - k, y + 5 - k, 2 * k + 1, 1, c);
}

// Ecran complet sans l'invite. lines : n lignes deja formatees (5 au plus). Renvoie la ligne de l'invite.
static int dcGateScene(uint16_t *fb, DcGateText txt, const char *title, const char *const *lines, int n) {
	if (g_dcGateBg) {
		memcpy(fb, g_dcGateBg, 640 * 480 * 2);
		const int py = g_dcGatePanel[1], ph = g_dcGatePanel[3];
		const int th = n ? 64 + 30 * n - 6 : 24; // titre, filet, lignes
		const int y0 = py + (ph - th) / 2;
		dcGateCenter(fb, txt, y0 + 1, dcGateRgb(236, 214, 170), title); // relief clair sous le titre
		dcGateCenter(fb, txt, y0, dcGateRgb(138, 22, 14), title);
		if (n) {
			dcGateRule(fb, y0 + 42);
			for (int i = 0; i < n; i++) dcGateCenter(fb, txt, y0 + 64 + i * 30, dcGateRgb(56, 32, 12), lines[i]);
		}
		return py + ph + 10;
	}
	dcGateBackdrop(fb);
	dcGateSkull(fb, 320, 24, 3);
	const int py = 120, ph = n ? 104 + 30 * n : 96;
	dcGateParchment(fb, 34, py, 572, ph);
	dcGateCenter(fb, txt, py + 22, dcGateRgb(138, 22, 14), title);
	if (n) {
		dcGateRule(fb, py + 62);
		for (int i = 0; i < n; i++) dcGateCenter(fb, txt, py + 80 + i * 30, dcGateRgb(56, 32, 12), lines[i]);
	}
	return py + ph + 26;
}

// Invite sous le parchemin (entre le parchemin et les vagues, sur le ciel seul) : seule sa bande est redessinee
// quand elle clignote, pour ne pas faire scintiller l'ecran (dessin direct dans l'image affichee).
// state : 0 cachee, 1 allumee, 2 attenuee.
static void dcGatePrompt(uint16_t *fb, DcGateText txt, int y, const char *prompt, int state) {
	if (g_dcGateBg) { // sur le sable : bande du fond remise, texte rouge sombre avec un relief clair
		memcpy(fb + (y - 2) * 640, g_dcGateBg + (y - 2) * 640, 640 * 30 * 2);
		if (state == 1) {
			dcGateCenter(fb, txt, y + 1, dcGateRgb(250, 238, 206), prompt);
			dcGateCenter(fb, txt, y, dcGateRgb(128, 20, 12), prompt);
		} else if (state == 2) {
			dcGateCenter(fb, txt, y, dcGateRgb(178, 128, 92), prompt);
		}
		return;
	}
	dcGateSky(fb, y - 2, y + 28);
	if (state == 1) {
		dcGateCenter(fb, txt, y + 1, dcGateRgb(2, 4, 12), prompt);
		dcGateCenter(fb, txt, y, dcGateRgb(255, 214, 80), prompt);
	} else if (state == 2) {
		dcGateCenter(fb, txt, y, dcGateRgb(140, 112, 48), prompt);
	}
}
