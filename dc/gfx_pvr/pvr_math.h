/* Maths 3D de GfxPVR : pile de matrices "a la OpenGL" (colonnes-majeures, memes conventions que TinyGL
 * pour que le code moteur grim se transpose a l'identique), projection, clipping du plan near.
 * Pur C++ (testable sur PC). Sur Dreamcast, les boucles chaudes (mul4x4, transformation de sommets)
 * pourront etre remplacees par SH4ZAM via PVR_USE_SH4ZAM sans changer l'API. */
#ifndef PVR_MATH_H
#define PVR_MATH_H
#include <math.h>
#include <string.h>
#include <stdint.h>

namespace PvrMath {

struct Mat4 {
	float m[16]; // m[col*4 + row], comme GL
	static Mat4 identity() { Mat4 r; memset(r.m, 0, sizeof r.m); r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1.f; return r; }
};

// r = a * b
inline Mat4 mul(const Mat4 &a, const Mat4 &b) {
	Mat4 r;
	for (int c = 0; c < 4; c++)
		for (int row = 0; row < 4; row++) {
			float s = 0;
			for (int k = 0; k < 4; k++) s += a.m[k * 4 + row] * b.m[c * 4 + k];
			r.m[c * 4 + row] = s;
		}
	return r;
}

inline Mat4 translation(float x, float y, float z) { Mat4 r = Mat4::identity(); r.m[12] = x; r.m[13] = y; r.m[14] = z; return r; }
inline Mat4 scaling(float x, float y, float z) { Mat4 r = Mat4::identity(); r.m[0] = x; r.m[5] = y; r.m[10] = z; return r; }
inline Mat4 rotation(float deg, float x, float y, float z) {
	float len = sqrtf(x * x + y * y + z * z);
	if (len == 0.f) return Mat4::identity();
	x /= len; y /= len; z /= len;
	float a = deg * 3.14159265358979f / 180.f, c = cosf(a), s = sinf(a), t = 1.f - c;
	Mat4 r = Mat4::identity();
	r.m[0] = t * x * x + c;     r.m[4] = t * x * y - s * z; r.m[8]  = t * x * z + s * y;
	r.m[1] = t * x * y + s * z; r.m[5] = t * y * y + c;     r.m[9]  = t * y * z - s * x;
	r.m[2] = t * x * z - s * y; r.m[6] = t * y * z + s * x; r.m[10] = t * z * z + c;
	return r;
}
inline Mat4 frustum(float l, float r, float b, float t, float n, float f) {
	Mat4 o; memset(o.m, 0, sizeof o.m);
	o.m[0] = 2 * n / (r - l); o.m[5] = 2 * n / (t - b);
	o.m[8] = (r + l) / (r - l); o.m[9] = (t + b) / (t - b);
	o.m[10] = -(f + n) / (f - n); o.m[11] = -1.f;
	o.m[14] = -2 * f * n / (f - n);
	return o;
}

// Pile de matrices : MODELVIEW et PROJECTION, profondeur 16 chacune.
class MatrixStack {
public:
	enum Mode { MODELVIEW = 0, PROJECTION = 1 };
	MatrixStack() { reset(); }
	void reset() { for (int i = 0; i < 2; i++) { _sp[i] = 0; _s[i][0] = Mat4::identity(); } _mode = MODELVIEW; }
	void mode(Mode m) { _mode = m; }
	Mode currentMode() const { return _mode; }
	Mat4 &top() { return _s[_mode][_sp[_mode]]; }
	const Mat4 &modelview() const { return _s[MODELVIEW][_sp[MODELVIEW]]; }
	const Mat4 &projection() const { return _s[PROJECTION][_sp[PROJECTION]]; }
	void push() { if (_sp[_mode] < 15) { _s[_mode][_sp[_mode] + 1] = _s[_mode][_sp[_mode]]; _sp[_mode]++; } }
	void pop() { if (_sp[_mode] > 0) _sp[_mode]--; }
	void loadIdentity() { top() = Mat4::identity(); }
	void multf(const float *m16) { Mat4 b; memcpy(b.m, m16, sizeof b.m); top() = mul(top(), b); }
	void translate(float x, float y, float z) { top() = mul(top(), translation(x, y, z)); }
	void scale(float x, float y, float z) { top() = mul(top(), scaling(x, y, z)); }
	void rotate(float deg, float x, float y, float z) { top() = mul(top(), rotation(deg, x, y, z)); }
	void frustumf(float l, float r, float b, float t, float n, float f) { top() = mul(top(), frustum(l, r, b, t, n, f)); }
	int depth(Mode m) const { return _sp[m]; }
private:
	Mat4 _s[2][16];
	int _sp[2];
	Mode _mode;
};

struct ClipVert { float x, y, z, w;  float u, v;  float r, g, b, a; };

// Transforme (px,py,pz) par modelview puis projection.
inline ClipVert toClip(const Mat4 &mv, const Mat4 &pr, float px, float py, float pz) {
	float e[4];
	for (int row = 0; row < 4; row++) e[row] = mv.m[row] * px + mv.m[4 + row] * py + mv.m[8 + row] * pz + mv.m[12 + row];
	ClipVert c;
	c.u = c.v = 0.f; c.r = c.g = c.b = c.a = 0.f; // pas de memset (appel de fonction a chaque sommet)
	float o[4];
	for (int row = 0; row < 4; row++) o[row] = pr.m[row] * e[0] + pr.m[4 + row] * e[1] + pr.m[8 + row] * e[2] + pr.m[12 + row] * e[3];
	c.x = o[0]; c.y = o[1]; c.z = o[2]; c.w = o[3];
	return c;
}

inline ClipVert lerp(const ClipVert &a, const ClipVert &b, float t) {
	ClipVert r;
	const float *pa = &a.x, *pb = &b.x; float *pr = &r.x;
	for (int i = 0; i < 10; i++) pr[i] = pa[i] + (pb[i] - pa[i]) * t;
	return r;
}

// Coupe un triangle contre le plan w > nearW (clip.w proche de la camera). Retourne 0, 3 ou 4 sommets (polygone convexe).
inline int clipNear(const ClipVert in[3], ClipVert out[4], float nearW = 0.01f) {
	int n = 0;
	for (int i = 0; i < 3; i++) {
		const ClipVert &a = in[i], &b = in[(i + 1) % 3];
		const bool ia = a.w > nearW, ib = b.w > nearW;
		if (ia) out[n++] = a;
		if (ia != ib) out[n++] = lerp(a, b, (nearW - a.w) / (b.w - a.w));
		if (n > 4) return 4;
	}
	return n;
}

struct ScreenVert { float x, y, z, u, v; uint32_t argb; };
// Division perspective + viewport (640x480 par defaut). z = 1/w (convention PVR : plus grand = plus proche).
inline ScreenVert toScreen(const ClipVert &c, int W, int H) {
	float iw = 1.f / c.w;
	ScreenVert s;
	s.x = (c.x * iw + 1.f) * 0.5f * W;
	s.y = (1.f - c.y * iw) * 0.5f * H;
	s.z = iw;
	s.u = c.u; s.v = c.v;
	auto cl = [](float f) { return (uint32_t)(f < 0.f ? 0.f : (f > 255.f ? 255.f : f)); };
	s.argb = (cl(c.a) << 24) | (cl(c.r) << 16) | (cl(c.g) << 8) | cl(c.b);
	return s;
}

// GL : face avant = sens horaire (glFrontFace(CW)) en repere y-haut. En coordonnees ecran (y vers le bas),
// la face avant a un produit vectoriel > 0.
inline bool isFrontFacing(const ScreenVert &a, const ScreenVert &b, const ScreenVert &c) {
	return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x) > 0.f;
}

// Construction de bandes de triangles a partir de triangles indexes (utilise par GfxPVR::drawEMIModelFace et teste
// sur PC par tools/pvr_strip_test.cpp). Pour chaque triangle visible, add() appelle push(indice) pour 1 sommet
// (le triangle prolonge la bande : il contient ses deux derniers sommets) ou 3 sommets (nouvelle bande, precedee de
// brk() qui termine la precedente). Le PVR forme le triangle k d'une bande avec les sommets k, k+1, k+2 ; le
// culling etant fait en logiciel, l'ordre des sommets d'un triangle n'importe pas. next : triangle suivant (ou
// nullptr), pour commencer une bande par l'ordre qui met en dernier l'arete partagee avec lui.
struct StripBuilder {
	uint16_t a = 0, b = 0;
	int len = 0;
	template<class Push, class Brk>
	void add(const uint16_t id[3], const uint16_t *next, Push push, Brk brk) {
		if (len >= 3) {
			// Le triangle prolonge la bande s'il contient l'arete (a, b) : le troisieme sommet vaut alors
			// i0 ^ i1 ^ i2 ^ a ^ b. Tests sans branche (une seule a la fin), au lieu de 3 x 2 comparaisons.
			const uint16_t i0 = id[0], i1 = id[1], i2 = id[2];
			const int hasA = (i0 == a) | (i1 == a) | (i2 == a);
			const int hasB = (i0 == b) | (i1 == b) | (i2 == b);
			const uint16_t x = (uint16_t)(i0 ^ i1 ^ i2 ^ a ^ b);
			if (hasA & hasB & (a != b) & (x != a) & (x != b)) {
				push(x);
				a = b; b = x; len++;
				return;
			}
		}
		if (len > 0) brk();
		uint16_t o[3] = { id[0], id[1], id[2] };
		if (next) {
			const bool h0 = next[0] == id[0] || next[1] == id[0] || next[2] == id[0];
			const bool h1 = next[0] == id[1] || next[1] == id[1] || next[2] == id[1];
			const bool h2 = next[0] == id[2] || next[1] == id[2] || next[2] == id[2];
			if (h0 && h1 && !h2) { o[0] = id[2]; o[1] = id[0]; o[2] = id[1]; }      // arete (0,1) en dernier
			else if (h2 && h0 && !h1) { o[0] = id[1]; o[1] = id[2]; o[2] = id[0]; } // arete (2,0) en dernier
		}
		push(o[0]); push(o[1]); push(o[2]);
		a = o[1]; b = o[2]; len = 3;
	}
	// triangle saute (cache ou coupe) : la bande en cours s'arrete
	template<class Brk> void cut(Brk brk) { if (len > 0) brk(); len = 0; }
};

} // namespace PvrMath
#endif
