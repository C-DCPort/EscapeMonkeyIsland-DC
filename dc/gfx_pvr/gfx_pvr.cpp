#include "engines/grim/gfx_pvr.h"
#include "graphics/surface.h"
#include "engines/grim/bitmap.h"
#include "engines/grim/grim.h"
#include "engines/grim/actor.h"
#include "engines/grim/font.h"
#include "engines/grim/textobject.h"
#include "engines/grim/color.h"
#include "engines/grim/set.h"
#include "engines/grim/sector.h"
#include "engines/grim/emi/modelemi.h"
#include "engines/grim/sprite.h"
#include "engines/grim/primitives.h"
#include "engines/grim/resource.h"
#include "engines/grim/material.h"
#include "math/glmath.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef EMI_DC
#include "pvr_hal_kos.h"
#include <dc/matrix.h>
#endif
#ifdef EMI_DC
#include "engines/grim/localize.h"
#include "engines/grim/lua/lua.h"
#include "common/archive.h"
#include "common/stream.h"
#endif

// PVRSTAT : triangles des modeles traites, ecartes (dos), sommets transformes, sommets envoyes, us dans drawStrips
uint32_t g_emiFaceStat[6]; // [5] : triangles ecartes (sommet aberrant : NaN ou position ecran demesuree)
// numero de l'image dessinee (modelemi.cpp, patch lithalf : eclairage une image sur deux)
uint32_t g_emiDrawFrame = 0;
size_t emiHeapFreeBytes(); // dc/emi/stubs.cpp : RAM libre (tas + marge au-dessus)
uint32_t g_emiTextCacheStat[4] = {0, 0, 0, 0}; // lignes de texte reprises du cache, rendues, textures perdues (identifiant
// recycle pour une autre texture), textes refaits au dessin (PVRSTAT)
uint32_t g_emiColStat[2] = {0, 0}; // couleurs des sommets d'un modele recalculees / reprises (patch colcache, PVRSTAT)
#ifdef EMI_DC
extern "C" unsigned long long emiMicros(void); // dc/emi/stubs.cpp
#include <sh4zam/shz_scalar.h>
#endif
uint32_t emi_gfx_cnt[8]; // [7]drawSprite [0]drawBitmap [1]bitmap sans texc [2]startActorDraw [3]drawEMIModelFace [4]drawTextObject [5]createTexture [6]flipBuffer


#ifdef EMI_DC
extern bool (*g_pvrVramPurge)(); // pvr_hal_kos.cpp : materiaux inutilises liberes avant d'evincer le decor
extern bool (*g_pvrVideoRelease)(); // pvr_hal_kos.cpp (video-mem) : anneau video rendu avant d'evincer le decor
extern bool (*g_emiYuvSink)(const unsigned char *y, const unsigned char *u, const unsigned char *v, int w, int h, int yPitch, int uvPitch);
#endif

// Hors de l'espace Grim : declares 'extern' au niveau global dans movie.cpp (patch movieahead).
int g_emiMovieRing = 1, g_emiMovieWriteFrame = 0, g_emiMovieShowFrame = 0;
int g_emiMovieRingWant = 1; // 3 pour les cinematiques, 1 pour les videos en boucle des decors (VRAM)
// Patch moviepend : vrai pendant un decodage d'avance (movie.cpp) ; une image dont le tampon de l'anneau est encore
// a l'ecran attend alors dans le decodeur au lieu d'etre refusee. Nombre d'images en attente, envoi, abandon.
bool g_emiMoviePendOk = false;
int g_emiMoviePending();     // images en attente dans les plans du decodeur (au plus 2)
int g_emiMovieQueued();      // toutes les images en attente (decodeur et RAM)
int g_emiMovieRamFrames();   // tampons d'image alloues en RAM pour la video en cours
int g_emiMovieRamMax();      // tampons d'image en RAM au plus
bool g_emiMovieFlushPending();
void g_emiMovieDropPending();
#ifdef EMI_DC
#include <malloc.h>
#include <unistd.h>
#include <sh4zam/shz_mem.h>
#endif
// Diagnostic (bascule L+R+X, dc_console.cpp) : vrai = le convertisseur YUV du PVR n'est plus utilise, les images
// passent par la conversion logicielle du decodeur Bink (texture RGB565).
volatile bool g_emiNoHwYuv = false;
// Ombres portees des personnages (EMI : ActorActivateShadow, ex. grotte du butin). Coupees par defaut ;
// EMI_SHADOWS=1 a la construction les active au demarrage ; L + R + haut (croix) les active / coupe en jeu
// (dc_console.cpp). Hors du namespace Grim : lue aussi par dc_console.cpp.
#ifdef EMI_SHADOWS
bool g_emiShadows = true;
#else
bool g_emiShadows = false;
#endif

// Pose par Material::select (patch texhalf) : texture d'un materiau anime, chargee a moitie de sa resolution.
bool g_emiTexHalf = false;
uint32_t g_emiTexHalfCount = 0, g_emiTexHalfSaved = 0; // textures reduites, octets de VRAM gagnes
// Patch animvq : textures animees chargees en VQ precalculee (tools/emi_animvq.py) ; octets gagnes sur la pleine
// resolution 16 bits ; fichiers .pvq refuses (en-tete, taille, VRAM : la texture repasse par le TGA)
uint32_t g_emiTexVqCount = 0, g_emiTexVqSaved = 0, g_emiTexVqFail = 0;
// Patch tilvq : tuiles de decor chargees en VQ, octets gagnes, tuiles ecartees (texels de controle differents)
uint32_t g_emiTileVqCount = 0, g_emiTileVqSaved = 0, g_emiTileVqMismatch = 0;

namespace Grim {

namespace { static bool textCachePurgeOne(); } // cache des textures de texte (plus bas)
#ifdef EMI_DC
static bool pvrPurgeMaterial() { return textCachePurgeOne() || MaterialData::purgeOldestUnused(); }
static GfxPVR *s_yuvTarget = nullptr;
// video-mem : journal du 23/11 (anneau de 6 textures) : le decor suivant l'intro se charge avant que l'anneau ne soit
// rendu (fin d'image sans video), 4 textures du decor refusees faute de VRAM. Une allocation du jeu qui ne passe pas
// rend d'abord l'anneau d'une video qui n'a pas ete dessinee a l'image en cours.
static bool pvrVideoRelease() { return s_yuvTarget && s_yuvTarget->releaseIdleRing(); }
// Empreinte d'un plan (mots de 32 bits, meme calcul que tools/tests/bink_compare.cpp -y) : compare le decodage
// Dreamcast a celui du PC image par image.
static uint32_t emiPlaneHash(const unsigned char *p, int pitch, int rows) {
	const uint32_t *w = (const uint32_t *)p;
	const uint32_t n = (uint32_t)pitch * (uint32_t)rows / 4;
	uint32_t h = 2166136261u;
	for (uint32_t i = 0; i < n; i++) h = (h ^ w[i]) * 16777619u;
	return h;
}
static bool emiYuvSink(const unsigned char *y, const unsigned char *u, const unsigned char *v, int w, int h, int yPitch, int uvPitch) {
	// 150 premieres images de chaque video : empreintes Y, U, V dans le journal
	if (g_emiMovieWriteFrame >= 0 && g_emiMovieWriteFrame < 150 && !(((uintptr_t)y | (uintptr_t)u | (uintptr_t)v | yPitch | uvPitch) & 3))
		fprintf(stderr, "BINKH %d %08x %08x %08x\n", g_emiMovieWriteFrame, (unsigned)emiPlaneHash(y, yPitch, h),
			(unsigned)emiPlaneHash(u, uvPitch, h / 2), (unsigned)emiPlaneHash(v, uvPitch, h / 2));
	if (g_emiNoHwYuv)
		return false;
	return s_yuvTarget && s_yuvTarget->uploadYuvFrame(y, u, v, w, h, yPitch, uvPitch);
}
#endif


namespace {
// Donnees d'une ligne de texte (stockees dans TextObject::_userData)
struct PvrTextLine {
	uint32_t tex; int w, h, texW, texH, x, y;
	// cle et decalages pour le cache, copies a la creation : a la destruction, le TextObject a parfois deja libere
	// ses lignes (~TextObject : delete[] _lines avant destroyTextObject)
	int xAdj, pad, speech, justify; uint32_t color; const void *font; Common::String str;
	uint32_t gen; // numero de creation de la texture (PvrHal::texGen) : identifiant encore a nous ?
};
// En-tete du tableau des lignes (TextObject::_userData) : nombre de lignes a la creation (destroyTextObject ne
// depend plus de getNumLines()) et image du dernier essai pour une ligne restee sans texture
struct PvrTextHead { int n; uint32_t retryFrame; };
static inline PvrTextHead *textHead(const void *ud) { return ud ? (PvrTextHead *)((char *)ud - 32) : nullptr; }
static PvrTextLine *textLinesNew(int n) {
	char *m = new char[32 + sizeof(PvrTextLine) * (n > 0 ? n : 1)];
	PvrTextHead *h = (PvrTextHead *)m; h->n = n; h->retryFrame = 0;
	PvrTextLine *l = (PvrTextLine *)(m + 32);
	for (int i = 0; i < n; i++) new (&l[i]) PvrTextLine();
	return l;
}
static void textLinesDelete(PvrTextLine *l) {
	if (!l) return;
	PvrTextHead *h = textHead(l);
	for (int i = 0; i < h->n; i++) l[i].~PvrTextLine();
	delete[] (char *)h;
}
static int s_textLostLog = 0;

// Cache des textures de texte : les menus du jeu (choix de dialogue, insultes du bras de fer) detruisent et recreent
// leurs lignes a chaque deplacement de la selection (couleur changee) ; chaque ligne repassait par Font::render, la
// conversion et le twiddle (~100 ms par appui sur une fleche). Une ligne detruite garde sa texture ici ; recreee a
// l'identique (texte, police, couleur, replique ou non, justification), elle la reprend. Textures evictables : la
// HAL les rend d'elle-meme si la VRAM manque ; purge aussi avant les materiaux (pvrPurgeMaterial) et les videos.
struct PvrTextCacheEnt {
	Common::String str;
	const void *font;
	uint32_t color, stamp;
	int speech, justify, xAdj, pad, w, h, texW, texH;
	uint32_t tex, gen;
};
// 40 lignes et 384 Ko de VRAM au plus : au bar, plus de 5 Mo de textures vivantes et des lignes de 32 a 64 Ko
// morcelaient la VRAM (journal du 27/11 : « out of PVR memory » de KOS, rattrapes par la purge, en parcourant le menu)
enum { kTextCacheMax = 40, kTextCacheBytes = 384 * 1024 };
static uint32_t s_textCacheBytes = 0;
static PvrTextCacheEnt s_textCache[kTextCacheMax];
static uint32_t s_textCacheStamp = 0;
static PvrHal *s_textCacheHal = nullptr;
static bool textCachePurgeOne() {
	int best = -1;
	for (int i = 0; i < kTextCacheMax; i++)
		if (s_textCache[i].tex && (best < 0 || (int32_t)(s_textCache[i].stamp - s_textCache[best].stamp) < 0)) best = i;
	if (best < 0) return false;
	// identifiant recycle entre-temps pour une autre texture : surtout ne pas la detruire
	if (s_textCacheHal && s_textCacheHal->texGen(s_textCache[best].tex) == s_textCache[best].gen)
		s_textCacheHal->texDestroy(s_textCache[best].tex);
	else
		g_emiTextCacheStat[2]++;
	s_textCacheBytes -= (uint32_t)s_textCache[best].texW * s_textCache[best].texH * 2;
	s_textCache[best].tex = 0;
	s_textCache[best].str.clear();
	return true;
}
}
// dc_mpeg.cpp : toute la VRAM possible pour l'anneau video
extern "C" void dcTextCacheFlush() { while (textCachePurgeOne()) {} }

#ifdef EMI_DC
// Tuiles de decor envoyees pendant la lecture du .til (bitmap.cpp) : ids ranges dans _texIds au fil de l'eau.
static void pvrTileUpload(BitmapData *bitmap, int index, const Graphics::Surface &tile) {
	GfxPVR *gfx = static_cast<GfxPVR *>(g_driver);
	if (!bitmap->_texIds) {
		uint32_t *ids = new uint32_t[bitmap->_numImages];
		for (int i = 0; i < bitmap->_numImages; i++) ids[i] = 0;
		bitmap->_texIds = (void *)ids;
	}
	if (index >= 0 && index < bitmap->_numImages) {
		gfx->bgThumbTile(bitmap, index, tile);
		((uint32_t *)bitmap->_texIds)[index] = gfx->uploadTile(tile, bitmap->_fname.c_str(), index, bitmap->_numImages, index);
	}
}
#endif

GfxPVR::GfxPVR(PvrHal *hal) : _thumbValid(false), _bgCover(0), _bgValid(false), _hal(hal), _curTex(0), _curTexAlpha(false), _alpha(1.f), _currentActor(nullptr), _cullFaces(false), _lightsOn(false), _shadowR(0), _shadowG(0), _shadowB(0) {
#ifdef EMI_DC
	s_yuvTarget = this;
	g_emiYuvSink = emiYuvSink;
	if (hal) {
		g_dcTileUpload = pvrTileUpload;
		g_pvrVramPurge = pvrPurgeMaterial;
		g_pvrVideoRelease = pvrVideoRelease;
	}
#endif
	memset(_lights, 0, sizeof(_lights));
}

GfxPVR::~GfxPVR() {
#ifdef EMI_DC
	if (s_yuvTarget == this) { s_yuvTarget = nullptr; g_emiYuvSink = nullptr; }
	if (g_dcTileUpload == pvrTileUpload) g_dcTileUpload = nullptr;
#endif
}

void GfxPVR::setupScreen(int screenW, int screenH) {
	_screenWidth = screenW;
	_screenHeight = screenH;
}

bool GfxPVR::isHardwareAccelerated() {
	// TODO(PVR)
	return false;
}

bool GfxPVR::supportsShaders() {
	// TODO(PVR)
	return false;
}

void GfxPVR::setupCameraFrustum(float fov, float nclip, float fclip) {
	_ms.mode(PvrMath::MatrixStack::PROJECTION);
	_ms.loadIdentity();
	float right = nclip * tanf(fov / 2 * ((float)M_PI / 180));
	_ms.frustumf(-right, right, -right * 0.75f, right * 0.75f, nclip, fclip);
	_ms.mode(PvrMath::MatrixStack::MODELVIEW);
	_ms.loadIdentity();
}

void GfxPVR::positionCamera(const Math::Vector3d &pos, const Math::Vector3d &interest, float roll) {
	Math::Vector3d up_vec(0, 0, 1);
	_ms.rotate(roll, 0, 0, -1);
	if (pos.x() == interest.x() && pos.y() == interest.y())
		up_vec = Math::Vector3d(0, 1, 0);
	Math::Matrix4 lookMatrix = Math::makeLookAtMatrix(pos, interest, up_vec);
	_ms.multf(lookMatrix.getData());
	_ms.translate(-pos.x(), -pos.y(), -pos.z());
}

void GfxPVR::positionCamera(const Math::Vector3d &pos, const Math::Matrix4 &rot) {
	_ms.scale(1.0f, 1.0f, -1.0f);
	_currentPos = pos;
	_currentRot = rot;
}

// Copie transposee en une passe : Matrix4::transpose() passe par getValue/setValue (appels, bornes verifiees) et
// getProjection est appele tres souvent par les scripts (WorldToScreen) : 2.3 % du temps dans le bar.
static inline void pvrTransposeCopy(float *d, const float *m) {
	for (int r = 0; r < 4; r++) {
		d[r * 4 + 0] = m[0 * 4 + r];
		d[r * 4 + 1] = m[1 * 4 + r];
		d[r * 4 + 2] = m[2 * 4 + r];
		d[r * 4 + 3] = m[3 * 4 + r];
	}
}

Math::Matrix4 GfxPVR::getModelView() {
	Math::Matrix4 modelView;
	_ms.mode(PvrMath::MatrixStack::MODELVIEW);
	if (g_grim->getGameType() == GType_MONKEY4) {
		_ms.push();
		_ms.multf(_currentRot.getData());
		_ms.translate(-_currentPos.x(), -_currentPos.y(), -_currentPos.z());
		pvrTransposeCopy(modelView.getData(), _ms.modelview().m);
		_ms.pop();
	} else {
		pvrTransposeCopy(modelView.getData(), _ms.modelview().m);
	}
	return modelView;
}

Math::Matrix4 GfxPVR::getProjection() {
	Math::Matrix4 projection;
	pvrTransposeCopy(projection.getData(), _ms.projection().m);
	return projection;
}

void GfxPVR::clearScreen() {
	// Le PVR efface seul le fond a chaque scene (couleur de fond de la HAL).
}

void GfxPVR::clearDepthBuffer() {
	// TODO(PVR) : le Z-buffer materiel est efface a chaque scene.
}

// patch luagcidle (grim.cpp) : inventaire ouvert, lu par luaUpdate pour y placer le ramasse-miettes Lua
volatile int g_dcInvOpen = 0;

void GfxPVR::flipBuffer(bool opportunistic) {
	// "Opportuniste" : le moteur n'a rien redessine (video sans nouvelle image, pause...). TinyGL garde alors
	// l'image precedente ; le PVR, lui, reconstruit tout l'ecran a chaque scene : terminer une scene vide
	// afficherait du noir. On ne fait rien : le PVR continue d'afficher la derniere image rendue.
	if (opportunistic) {
		if (_hal) _hal->idleFrame(); // video MPEG en cours (PVR tenu par son fil) : le moteur ne tourne pas a vide
		return;
	}
	g_emiDrawFrame++;
	// Inventaire ouvert (Inventory.open, FALSE = nil) : cadence reguliere de 2 trames par image (setPace). Lu toutes
	// les 4 images : quelques images de retard a l'ouverture et a la fermeture, sans importance.
#ifdef EMI_DC
	if (_hal && (_frameNo & 3) == 0) {
		lua_beginblock();
		const lua_Object inv = lua_getglobal("Inventory");
		const bool on = lua_istable(inv) && !lua_isnil(lua_getfield(inv, "open"));
		lua_endblock();
		g_dcInvOpen = on;
		if (on != _paced) {
			_paced = on;
			_hal->setPace(on ? 2 : 0);
			fprintf(stderr, "PVR cadence %s (inventaire %s)\n", on ? "reguliere : 2 trames par image" : "libre", on ? "ouvert" : "ferme");
		}
	}
#endif
	// Image terminee sans video alors que l'anneau des cinematiques existe (retour au jeu) : on rend tout de
	// suite ses 3 Mo de VRAM (le decor du jeu en a besoin). Une seule texture (videos des decors) : apres ~2 s.
	if (_ringN > 1 && _movieDrawnAt != _frameNo)
		destroyRing();
	else if (_ringN && _frameNo - _movieDrawnAt > 60)
		destroyRing();
	_frameNo++;
	if (_hal) {
		drawOsd();
		_hal->endFrame();
		// capture demandee pendant une image (scene ouverte : rendu en texture impossible) : faite ici, entre deux
		// images, sur l'image d'AVANT (celle du jeu). L'image qui vient de se terminer contient deja le menu : le
		// Lua le met en place dans la meme image que ScreenshotForSavegame (les vignettes montraient le papier du
		// menu). Si l'avant-derniere image n'est pas rejouable : miniature du decor.
		if (_thumbDeferred) {
			_thumbDeferred = false;
			_thumbValid = captureThumb(true);
		}
		_hal->beginFrame();
	}
}

// Message a l'ecran (dc_console.cpp, sur Dreamcast seulement : symbole faible, absent du build PC) : dessine en
// dernier, en bas de l'ecran, par-dessus l'image du jeu.
extern "C" const uint16_t *dc_osd_bitmap(unsigned *ver) __attribute__((weak));
extern "C" const uint16_t *dc_perf_bitmap(unsigned *ver, int *rows) __attribute__((weak));
extern "C" void dc_perf_set(int on) __attribute__((weak));

// Jauges de performance (option "Jauges de performance" du menu, dc_menu.lua : global dc_perf lue toutes les
// 30 images) : bitmap de dc_console.cpp, en bas a gauche, reduit aux 3/4, semi-transparent.
void GfxPVR::drawPerf() {
	if (dc_perf_set && _frameNo % 30 == 0) {
		lua_beginblock();
		const bool on = !lua_isnil(lua_getglobal("dc_perf"));
		lua_endblock();
		dc_perf_set(on);
	}
	unsigned ver = 0;
	int rows = 0;
	const uint16_t *pix = dc_perf_bitmap ? dc_perf_bitmap(&ver, &rows) : nullptr;
	if (!pix)
		return;
	if (!_perfTex)
		_perfTex = _hal->texCreateLinear(512, 128);
	if (!_perfTex)
		return;
	if (ver != _perfVer) {
		_hal->texUploadLinear(_perfTex, pix, 512, rows, 512 * 2);
		_perfVer = ver;
	}
	PvrQuad q;
	q.tex = _perfTex;
	// en bas a gauche (le haut de l'ecran porte deja beaucoup de textes du jeu), au-dessus du message a l'ecran
	// s'il y en a un ; semi-transparent : le jeu reste visible derriere
	unsigned osdVer = 0;
	const bool osd = dc_osd_bitmap && dc_osd_bitmap(&osdVer);
	q.w = 384.f; q.h = rows * 0.75f;
	q.x = 12.f; q.y = (osd ? 428.f : 472.f) - q.h;
	q.u0 = 0.f; q.v0 = 0.f; q.u1 = 1.f; q.v1 = rows / 128.f;
	q.useDepth = false; q.z = 0.f;
	q.argb = 0xa0ffffffu; q.blend = true;
	_hal->drawQuad(q);
}

void GfxPVR::drawOsd() {
	drawPerf();
	unsigned ver = 0;
	const uint16_t *pix = dc_osd_bitmap ? dc_osd_bitmap(&ver) : nullptr;
	if (!pix)
		return;
	if (!_osdTex)
		_osdTex = _hal->texCreateLinear(512, 32);
	if (!_osdTex)
		return;
	if (ver != _osdVer) {
		_hal->texUploadLinear(_osdTex, pix, 512, 32, 512 * 2);
		_osdVer = ver;
	}
	PvrQuad q;
	q.tex = _osdTex;
	q.x = 64.f; q.y = 432.f; q.w = 512.f; q.h = 32.f;
	q.u0 = 0.f; q.v0 = 0.f; q.u1 = 1.f; q.v1 = 1.f;
	q.useDepth = false; q.z = 0.f;
	q.argb = 0xffffffffu; q.blend = false;
	_hal->drawQuad(q);
}

void GfxPVR::getScreenBoundingBox(const Mesh *mesh, int *x1, int *y1, int *x2, int *y2) {
	// TODO(PVR)
	(void)mesh;
	(void)x1;
	(void)y1;
	(void)x2;
	(void)y2;
}

void GfxPVR::getScreenBoundingBox(const EMIModel *mesh, int *x1, int *y1, int *x2, int *y2) {
	// TODO(PVR)
	(void)mesh;
	(void)x1;
	(void)y1;
	(void)x2;
	(void)y2;
}

void GfxPVR::getActorScreenBBox(const Actor *actor, Common::Point &p1, Common::Point &p2) {
	// Meme calcul que GfxTinyGL::getActorScreenBBox : boite 3D de l'acteur projetee a l'ecran. Sert a placer
	// les sous-titres au-dessus du personnage qui parle (sans elle : position "hors champ", en haut a gauche).
	p1.x = 1000; p1.y = 1000;
	p2.x = -1000; p2.y = -1000;
	if (!actor)
		return;
	Math::Vector3d bboxPos, bboxSize;
	actor->getBBoxInfo(bboxPos, bboxSize);
	const Math::Matrix4 m = actor->getFinalMatrix();
	bboxPos = bboxPos + actor->getWorldPos();
	_ms.mode(PvrMath::MatrixStack::MODELVIEW);
	_ms.push();
	_ms.multf(_currentRot.getData());
	_ms.translate(-_currentPos.x(), -_currentPos.y(), -_currentPos.z());
	const PvrMath::Mat4 mv = _ms.modelview(), pr = _ms.projection();
	_ms.pop();
	int minX = 1000, minY = 1000, maxX = -1000, maxY = -1000;
	for (int x = 0; x < 2; x++) {
		for (int y = 0; y < 2; y++) {
			for (int z = 0; z < 2; z++) {
				Math::Vector3d added(bboxSize.x() * 0.5f * (x * 2 - 1), bboxSize.y() * 0.5f * (y * 2 - 1), bboxSize.z() * 0.5f * (z * 2 - 1));
				m.transform(&added, false);
				const Math::Vector3d p = bboxPos + added;
				const PvrMath::ClipVert cv = PvrMath::toClip(mv, pr, p.x(), p.y(), p.z());
				if (cv.w == 0.f)
					continue;
				const float iw = 1.f / cv.w;
				const int sx = (int)((1.f + cv.x * iw) * 0.5f * _screenWidth);
				const int syUp = (int)((1.f + cv.y * iw) * 0.5f * _screenHeight); // repere GL (y vers le haut)
				if (sx < minX) minX = sx;
				if (sx > maxX) maxX = sx;
				if (syUp < minY) minY = syUp;
				if (syUp > maxY) maxY = syUp;
			}
		}
	}
	p1.x = minX; p2.x = maxX;
	if (minY == 1000) { // aucun point projetable
		p1.y = 1000; p2.y = -1000;
		return;
	}
	// comme TinyGL : y inverse (haut de l'ecran = 0)
	p1.y = _screenHeight - maxY;
	p2.y = _screenHeight - minY;
}

// Matrice de projection d'ombre sur un plan (meme calcul que GfxOpenGL/GfxTinyGL::shadowProjection).
static void dcShadowMatrix(float mat[16], const Math::Vector3d &light, const Math::Vector3d &plane, const Math::Vector3d &normal,
                           bool dontNegate) {
	float nx = normal.x(), ny = normal.y(), nz = normal.z();
	if (!dontNegate) { nx = -nx; ny = -ny; nz = -nz; }
	const float lx = light.x(), ly = light.y(), lz = light.z();
	const float d = nx * lx + ny * ly + nz * lz;
	const float c = plane.x() * nx + plane.y() * ny + plane.z() * nz - d;
	mat[0] = lx * nx + c; mat[4] = ny * lx;     mat[8] = nz * lx;      mat[12] = -lx * c - lx * d;
	mat[1] = nx * ly;     mat[5] = ly * ny + c; mat[9] = nz * ly;      mat[13] = -ly * c - ly * d;
	mat[2] = nx * lz;     mat[6] = ny * lz;     mat[10] = lz * nz + c; mat[14] = -lz * c - lz * d;
	mat[3] = nx;          mat[7] = ny;          mat[11] = nz;          mat[15] = -d;
}

void GfxPVR::startActorDraw(const Actor *act) {
	emi_gfx_cnt[2]++;
	// Meme enchainement que GfxTinyGL::startActorDraw (hors ombres : TODO(PVR)).
	using PvrMath::MatrixStack;
	const Actor *actor = act;
	_currentActor = actor;
	_ms.mode(MatrixStack::PROJECTION);
	_ms.push();
	_ms.mode(MatrixStack::MODELVIEW);
	_ms.push();
	if (g_grim->getGameType() == GType_MONKEY4 && !actor->isInOverworld()) {
		_ms.multf(_currentRot.getData());
		_ms.translate(-_currentPos.x(), -_currentPos.y(), -_currentPos.z());
	}
	// Passe d'ombre (Actor::drawCostume) : personnage ecrase sur le plan du sol, comme GL. Pas de stencil sur le PVR
	// (drawShadowPlanes) : l'ombre n'est pas coupee aux bords du plan.
	// Une seule ombre par personnage et par image (log 012, repaire secret uch : plusieurs plans d'ombre actifs, 3 100 ->
	// 10 200 triangles par image, 45 -> 18 fps) : les passes suivantes du meme acteur sont sautees.
	_shadowSkip = false;
	if (_currentShadowArray) {
		if (_shadowActor == act && _shadowFrame == _frameNo)
			_shadowSkip = true;
		_shadowActor = act;
		_shadowFrame = _frameNo;
	}
	if (_currentShadowArray && g_emiShadows && !_shadowSkip && !_currentShadowArray->planeList.empty()) {
		Sector *sec = _currentShadowArray->planeList.front().sector;
		float sm[16];
		dcShadowMatrix(sm, _currentShadowArray->pos, sec->getVertices()[0], sec->getNormal(), _currentShadowArray->dontNegate);
		_ms.multf(sm);
		// Ombre coplanaire au sol : z ecran = 1/w un peu plus grand (w divise par 1.002 dans la projection), pour passer
		// le test de profondeur (GL : polygon offset). x et y bougent de 0.2 % autour du centre (moins d'un pixel).
		_ms.mode(MatrixStack::PROJECTION);
		PvrMath::Mat4 pw = PvrMath::Mat4::identity();
		pw.m[15] = 1.0f / 1.002f;
		const PvrMath::Mat4 np = PvrMath::mul(pw, _ms.projection());
		_ms.loadIdentity();
		_ms.multf(np.m);
		_ms.mode(MatrixStack::MODELVIEW);
	}
	const float alpha = actor->getEffectiveAlpha();
	if (alpha < 1.f)
		_alpha = alpha;
	if (g_grim->getGameType() == GType_MONKEY4) {
		_cullFaces = true;
		if (actor->isInOverworld()) {
			const Math::Vector3d &pos = actor->getWorldPos();
			const Math::Quaternion &quat = actor->getRotationQuat();
			_ms.mode(MatrixStack::PROJECTION);
			_ms.loadIdentity();
			float right = 1, top = right * 0.75f, div = 6.0f;
			_ms.frustumf(-right / div, right / div, -top / div, top / div, 1.0f / div, 3276.8f);
			_ms.mode(MatrixStack::MODELVIEW);
			_ms.loadIdentity();
			_ms.scale(1.0f, 1.0f, -1.0f);
			_ms.translate(pos.x(), pos.y(), pos.z());
			_ms.multf(quat.toMatrix().getData());
		} else {
			Math::Matrix4 m = actor->getFinalMatrix();
			m.transpose();
			_ms.multf(m.getData());
		}
	} else {
		Math::Vector3d pos = actor->getWorldPos();
		const Math::Quaternion &quat = actor->getRotationQuat();
		const float &scale = actor->getScale();
		_ms.translate(pos.x(), pos.y(), pos.z());
		_ms.scale(scale, scale, scale);
		_ms.multf(quat.toMatrix().getData());
	}
}

void GfxPVR::finishActorDraw() {
	using PvrMath::MatrixStack;
	_ms.mode(MatrixStack::MODELVIEW);
	_ms.pop();
	_ms.mode(MatrixStack::PROJECTION);
	_ms.pop();
	_ms.mode(MatrixStack::MODELVIEW);
	_alpha = 1.f;
	_cullFaces = false;
	_currentActor = nullptr;
}

void GfxPVR::setShadow(Shadow *shadow) {
	// Garde meme ombres coupees : la passe d'ombre est alors sautee (drawEMIModelFace). Avant (fonction vide), cette
	// passe redessinait le personnage normalement, une 2e fois au meme endroit (cout double, rien de visible).
	_currentShadowArray = shadow;
}

void GfxPVR::drawShadowPlanes() {
	// GL remplit le stencil avec les plans d'ombre pour y limiter l'ombre : pas de stencil sur le PVR.
}

void GfxPVR::setShadowColor(byte r, byte g, byte b) {
	// TODO(PVR)
	(void)r;
	(void)g;
	(void)b;
}

void GfxPVR::getShadowColor(byte *r, byte *g, byte *b) {
	// TODO(PVR)
	(void)r;
	(void)g;
	(void)b;
}

void GfxPVR::set3DMode() {
	_ms.mode(PvrMath::MatrixStack::MODELVIEW);
}

void GfxPVR::translateViewpointStart() {
	_ms.mode(PvrMath::MatrixStack::MODELVIEW);
	_ms.push();
}

void GfxPVR::translateViewpoint(const Math::Vector3d &vec) {
	_ms.translate(vec.x(), vec.y(), vec.z());
}

void GfxPVR::rotateViewpoint(const Math::Angle &angle, const Math::Vector3d &axis) {
	_ms.rotate(angle.getDegrees(), axis.x(), axis.y(), axis.z());
}

void GfxPVR::rotateViewpoint(const Math::Matrix4 &rot) {
	_ms.multf(rot.getData());
}

void GfxPVR::translateViewpointFinish() {
	_ms.mode(PvrMath::MatrixStack::MODELVIEW);
	_ms.pop();
}

#ifdef EMI_DC
// Patch sqfast : envoi d'une bande vers les store queues, boucle serree. Avant (log 040) : ~45 instructions par
// sommet, dont des relectures sur la pile (compteur, alpha) forcees par le "memory" de l'asm pref et par la
// lambda ensureCol, et une multiplication pour l'adresse des coordonnees de texture. Ici : variables locales,
// pref decrit comme lisant les 32 octets du sommet (pas de barriere memoire globale), adresse uv par masque
// (0 sans texture : lit les deux zeros), dernier sommet (EOL) sorti de la boucle. Renvoie le compteur de sommets.
struct DcSqVert { uint32_t w[8]; };
static inline __attribute__((always_inline)) void dcSqEmit(uint32_t *__restrict d, uint32_t flag, uint32_t i,
		const uint32_t *__restrict XU, const char *__restrict TVb, uint32_t uvMask, const uint32_t *__restrict RGB,
		uint32_t aBits) {
	const uint32_t *sc = XU + (i << 2);
	const uint32_t *uv = (const uint32_t *)(TVb + ((i << 3) & uvMask));
	const uint32_t x = sc[0], y = sc[1], z = sc[2], u = uv[0], v = uv[1], col = aBits | RGB[i];
	d[0] = flag; d[1] = x; d[2] = y; d[3] = z;
	d[4] = u; d[5] = v; d[6] = col; d[7] = 0;
	__asm__ __volatile__("pref @%1" : : "m"(*(const DcSqVert *)d), "r"(d));
}
static inline __attribute__((always_inline)) uint32_t dcSqStrip(uint32_t *__restrict sqd, uint32_t sqn,
		const uint16 *__restrict p, uint len, const uint32_t *__restrict XU, const char *__restrict TVb, uint32_t uvMask,
		const uint32_t *__restrict RGB, uint32_t aBits) {
	if (!len)
		return sqn;
	const uint16 *const last = p + len - 1;
	for (; p < last; p++, sqn++)
		dcSqEmit(sqd + ((sqn & 1) << 3), kPvrVtx, *p, XU, TVb, uvMask, RGB, aBits);
	dcSqEmit(sqd + ((sqn & 1) << 3), kPvrVtxEol, *p, XU, TVb, uvMask, RGB, aBits);
	return sqn + 1;
}
#endif

void GfxPVR::drawEMIModelFace(const EMIModel *model, const EMIMeshFace *face) {
	emi_gfx_cnt[3]++;
	// Pipeline logiciel : sommets -> clip (modelview*projection) -> clipping near -> ecran -> culling -> PVR.
	// TODO(PVR) : ombres (_currentShadowArray), profondeur materielle fine, mipmaps.
	if (!_hal)
		return;
	// Passe d'ombre (Actor::drawCostume) : meme chemin que les faces normales (bandes, envoi direct), sans texture ni
	// melange, couleur unie de l'ombre (patch shadowfast : le chemin a part, un triangle a la fois, coutait ~10 ms).
	if (_currentShadowArray && (!g_emiShadows || _shadowSkip))
		return;
	const bool shadow = _currentShadowArray != nullptr;
	const uint16 *indices = (const uint16 *)face->_indexes;
	if (!shadow && face->_hasTexture && !_curTex)
		return; // materiau sans texture (ex. specialty non cree) : rien plutot qu'un aplat blanc
	const bool textured = !shadow && face->_hasTexture && _curTex;
	// Materiau additif (rayons de lumiere de la grotte, reflets d'eau) : toujours melange, en src*alpha + dst ;
	// sa texture noire ajoute 0 (avant : dessine en melange alpha normal ou opaque, rayons ternes / bords noirs).
	const bool additive = !shadow && _blendAdditive;
	const bool blend = !shadow && (additive || (face->_flags & (EMIMeshFace::kAlphaBlend | EMIMeshFace::kUnknownBlend)) ||
	                   (_currentActor && _currentActor->hasLocalAlpha()) || _alpha < 1.0f || (textured && _curTexAlpha));
	struct AddGuard { PvrHal *h; ~AddGuard() { if (h) h->setAdditive(false); } } addGuard{additive ? _hal : nullptr};
	if (additive) _hal->setAdditive(true);
	float alpha = shadow ? 1.f : _alpha;
	if (!shadow && model->_meshAlphaMode == Actor::AlphaReplace)
		alpha *= model->_meshAlpha;
	const PvrMath::Mat4 &mv = _ms.modelview(), &pr = _ms.projection();
	const uint nv = (uint)model->_numVertices;
	const float nearW = 0.01f;
	const float hw = 0.5f * _screenWidth, hh = 0.5f * _screenHeight;
	if (_xfStamp.size() < nv) {
		_xfStamp.resize(nv);
		_xfScr.resize(nv * 4 + 16); // + marge d'alignement et derniere ligne entiere
		_xfS4 = (float *)(((uintptr_t)&_xfScr[0] + 31) & ~(uintptr_t)31);
		_xfCol.resize(nv);
		_xfColStamp.resize(nv);
		for (uint i = 0; i < nv; i++) { _xfStamp[i] = 0; _xfColStamp[i] = 0; }
		_xfModel = nullptr; // tableaux neufs : positions a recalculer
	}
	// Nouvelle image, autre modele ou autre matrice : on invalide le cache des positions et on recalcule P*MV.
	if (model != _xfModel || _xfFrame != _frameNo || memcmp(mv.m, _xfMv, sizeof _xfMv) || memcmp(pr.m, _xfPr, sizeof _xfPr)) {
		_xfModel = model;
		_xfFrame = _frameNo;
		memcpy(_xfMv, mv.m, sizeof _xfMv);
		memcpy(_xfPr, pr.m, sizeof _xfPr);
		const PvrMath::Mat4 m = PvrMath::mul(pr, mv);
		memcpy(_mvp, m.m, sizeof _mvp);
		if (++_xfGen == 0) { // rebouclage : tout invalider
			for (uint i = 0; i < _xfStamp.size(); i++) _xfStamp[i] = 0;
			_xfGen = 1;
		}
		_xfColAlpha = -1.f; // couleurs a recalculer aussi (autre modele / autre image)
		// Tous les sommets du modele transformes d'un coup, en une boucle sans saut (au lieu d'un test "deja fait ?"
		// sur chacun des 3 sommets de chaque triangle : ~15 000 sauts par image au bar, chers sous Flycast).
		// _xfStamp[i] = 1 si le sommet est devant le plan proche (ecran valide), 0 sinon.
		float *const S = _xfS4;
		const Math::Vector3d *const V = model->_drawVertices;
#ifdef EMI_DC
		mat_load((const matrix_t *)_mvp);
#endif
		// Patch facefast : les positions de decoupage (x, y, z, w) ne sont plus gardees (seul le decoupage, rare, s'en
		// servait : il les recalcule) ; la fiche ecran est ecrite par lignes entieres de 2 sommets, reservees par MOVCA
		// sans lecture prealable de la memoire (avant : une lecture de ligne pour 2 a 3 sommets ecrits).
		// Corps en ligne (log 022 : en lambda, GCC l'avait sorti en fonction appelee par sommet, hors du code chaud
		// regroupe, avec un vrai appel a memcpy pour les drapeaux : +0.4 M instructions par image).
		uint32_t *const SU = (uint32_t *)S;
		// Patch allok : ET et OU des drapeaux de tous les sommets (sans saut) : tous devant et sains (cas courant)
		// -> l'envoi en bandes saute la verification sommet par sommet de chaque bande (log 039 : ~18 % du temps
		// de l'envoi des faces, premiere lecture de chaque fiche).
		uint32_t fAnd = 1u, fOr = 0u;
		for (uint i = 0; i < nv; i++) {
			const float *vp = V[i].getData();
#ifdef EMI_DC
			SHZ_PREFETCH(vp + 24); // sommets 8 plus loin
			if (!(i & 1))
				shz_dcache_alloc_line(S + i * 4); // ligne de 32 octets = fiches des sommets i et i+1, toute reecrite
#endif
			float x = vp[0], y = vp[1], z = vp[2], w = 1.f;
#ifdef EMI_DC
			mat_trans_nodiv(x, y, z, w);
			// fsrra(w*w) = 1/|w| : sans saut ; valeur sans objet si w <= plan proche (sommet alors marque dehors)
			const float iw = shz_invf_fsrra(w);
#else
			const float *M = _mvp;
			const float ox = M[0] * x + M[4] * y + M[8] * z + M[12];
			const float oy = M[1] * x + M[5] * y + M[9] * z + M[13];
			w = M[3] * x + M[7] * y + M[11] * z + M[15];
			x = ox; y = oy;
			const float iw = w > nearW ? 1.f / w : 0.f;
#endif
			float *sc = S + i * 4;
			const float sx = (x * iw + 1.f) * hw, sy = (1.f - y * iw) * hh;
			sc[0] = sx;
			sc[1] = sy;
			sc[2] = iw;
			// 1 : devant le plan proche ; 0 : derriere (decoupage) ; 2 : aberrant (NaN, ou a plus de 100 000 pixels :
			// un tel sommet tire un trait a travers l'ecran, le PVR ne decoupant pas si loin)
			// NaN / infini teste sur les bits (avec -ffast-math, x == x serait suppose toujours vrai)
			uint32_t bx, by, bw;
			__builtin_memcpy(&bx, &x, 4); __builtin_memcpy(&by, &y, 4); __builtin_memcpy(&bw, &w, 4);
			const bool sane = ((bx & 0x7f800000u) != 0x7f800000u) && ((by & 0x7f800000u) != 0x7f800000u) &&
			                  ((bw & 0x7f800000u) != 0x7f800000u);
			const bool front = w > nearW;
			const bool far = front && !(sx > -1e5f && sx < 1e5f && sy > -1e5f && sy < 1e5f);
			const uint32_t fl = !sane || far ? 2u : (front ? 1u : 0u);
			SU[i * 4 + 3] = fl;
			fAnd &= fl; fOr |= fl;
		}
		_xfAllOk = (fAnd & 1u) && !(fOr & 2u);
		g_emiFaceStat[2] += nv;
	}
	// Les couleurs dependent du sommet, de l'alpha du dessin et du drapeau "sans eclairage" de la face :
	// une generation par combinaison, pour ne les calculer qu'une fois par sommet et par image.
	const bool noLight = (face->_flags & EMIMeshFace::kNoLighting) != 0;
	if (alpha != _xfColAlpha || noLight != _xfColNoLight) {
		_xfColAlpha = alpha;
		_xfColNoLight = noLight;
		if (++_xfColGen == 0) {
			for (uint i = 0; i < _xfColStamp.size(); i++) _xfColStamp[i] = 0;
			_xfColGen = 1;
		}
	}
	const bool alphaReplace = !shadow && model->_meshAlphaMode == Actor::AlphaReplace;
	const bool localAlpha = alphaReplace && _currentActor && _currentActor->hasLocalAlpha();
#ifdef EMI_DC
	mat_load((const matrix_t *)_mvp); // XMTRX = P*MV : une instruction ftrv par sommet
#endif
	const uint32_t tex = textured ? _curTex : 0;
	g_emiFaceStat[0] += face->_faceLength;
	// Envoi direct (HAL KOS, mode direct) : sommets ecrits un a un dans les store queues, le dernier gardé en attente
	// (dp) jusqu'a savoir s'il termine la bande. Sinon : tampon reserve (stripReserve), comme avant.
	bool dir = face->_faceLength && _hal->directBegin(tex, blend);
	alignas(32) PvrRawVert dp;
	bool dpHave = false;
	uint dn = 0, dlen = 0, dtris = 0; // sommets envoyes, longueur de la bande en cours, triangles
	bool fast = false;
	uint32_t *sqd = nullptr; // patch stripdirect : store queues reservees, bandes ecrites directement
#if defined(EMI_DC) && !defined(EMI_NO_FACESTRIPS)
	// Patch facestrips : bandes de la face calculees une fois (gardees dans la face) et envoyees entieres, faces
	// arriere comprises : le PVR les elimine (en-tete avec culling) au lieu du test logiciel par triangle, et les
	// bandes ne sont plus coupees par chaque face arriere (log 021 : ~470 cycles par triangle dans cette boucle).
	if (!dir && face->_faceLength) {
		if (!face->_dcStripVerts)
			buildFaceStrips(face, indices);
#ifndef EMI_NO_STRIPDIRECT
		sqd = _hal->directBeginStrip(tex, blend, _cullFaces ? 3 : 1);
#endif
		if (sqd) {
			_raw = nullptr;
			fast = true;
		} else {
			_raw = _cullFaces ? _hal->stripReserveCull(tex, blend, (int)face->_dcStripVerts)
			                  : _hal->stripReserve(tex, blend, (int)face->_dcStripVerts);
			fast = _raw != nullptr;
		}
	}
	if (!fast)
#endif
	_raw = face->_faceLength && !dir ? _hal->stripReserve(tex, blend, 3 * face->_faceLength) : nullptr;
	_rawN = _rawStart = _rawTris = 0;
	// Tableaux et compteurs en variables locales : les ecritures dans les caches (uint32/float) ne forcent plus a
	// relire les membres de GfxPVR a chaque sommet.
	const float *const XS = _xfS4;
	const uint32_t *const XU = (const uint32_t *)_xfS4; // drapeaux : XU[i * 4 + 3]
	uint32_t *const XCS = &_xfColStamp[0];
	uint32_t *const XC = &_xfCol[0];
	const uint32_t cgen = _xfColGen;
	const Math::Vector3d *const LV = model->_lighting;
	const EMIColormap *const CM = model->_colorMap;
	static_assert(sizeof(Math::Vector2d) == 2 * sizeof(float), "Vector2d : 2 flottants contigus");
	static const float kZeroUV[2] = { 0.f, 0.f };
	const float *const TV = textured ? model->_texVerts[0].getData() : kZeroUV;
	const uint tvStride = textured ? 2 : 0;
	const bool cull = _cullFaces;
	uint nBack = 0;
	PvrRawVert *ro = dir ? &dp : _raw; // non nul : chemin d'ecriture directe (rawPush / rawBrk)
	uint rn = 0, rs = 0, rt = 0;
	// Couleur ARGB d'un sommet, une fois par generation (sommet, alpha du dessin, sans eclairage) ; alpha constant
	// sauf en AlphaReplace. Bornes 0-255 : un seul test dans le cas courant (valeur deja dans l'intervalle).
	// Face "decoupe" : sans texture, melange alpha, tous les sommets d'alpha 0 (grotte du butin : fx/unc/shaftcut, cone
	// attache a Guybrush). Invisible, elle n'ecrit que la profondeur pour couper les rayons de lumiere dessines ensuite.
	// L'alpha des sommets n'etait lu qu'en AlphaReplace : le cone sortait opaque, gris eclaire ("une robe").
	bool cutter = false;
	if (!shadow && !textured && !alphaReplace && (face->_flags & EMIMeshFace::kAlphaBlend)) {
		cutter = true;
		for (uint i = 0; i < nv && cutter; i++)
			if (model->_colorMap[i].a)
				cutter = false;
	}
	const int aConst = (alphaReplace || cutter) ? 0 : (int)(alpha * 255.f);
	auto clamp255 = [](int v) { return (unsigned)v > 255u ? (v < 0 ? 0 : 255) : v; };
	auto ensureCol = [&](uint16 index) {
		if (XCS[index] == cgen)
			return;
		const EMIColormap &cm = CM[index];
		int r = cm.r, g = cm.g, b = cm.b;
		if (!noLight) {
			const float *l = LV[index].getData();
			r = (int)(r * l[0]); g = (int)(g * l[1]); b = (int)(b * l[2]);
		}
		const int a = alphaReplace ? (int)(alpha * (cm.a * (localAlpha ? _currentActor->getLocalAlpha(model->_dcOrig ? model->_dcOrig[index] : index) : 1.f))) : aConst;
		XC[index] = ((uint32_t)clamp255(a) << 24) | ((uint32_t)clamp255(r) << 16) | ((uint32_t)clamp255(g) << 8) | (uint32_t)clamp255(b);
		XCS[index] = cgen;
	};
#ifdef EMI_DC
	// Patch colcache : couleurs RGB de tous les sommets du modele calculees d'un trait et gardees dans le modele tant
	// que son eclairage (_dcLitGen) ne change pas (eclairage repris ou differe : rien a refaire) ; l'alpha, constant
	// hors AlphaReplace, est ajoute a l'envoi. Meme resultat que ensureCol (memes conversions, memes bornes).
	const uint32_t *RGB = nullptr;
	uint32_t aBits = 0;
	if (!alphaReplace && nv > 0) {
		EMIModel *mm = const_cast<EMIModel *>(model);
		const int k = noLight ? 1 : 0;
		const uint32 key = noLight ? 1u : mm->_dcLitGen;
		if (mm->_dcRgbGen[k] != key || mm->_dcRgb[k].size() != nv) {
			mm->_dcRgb[k].resize(nv);
			uint32 *D = &mm->_dcRgb[k][0];
			for (uint i = 0; i < nv; i++) {
				const EMIColormap &cm = CM[i];
				int r = cm.r, g = cm.g, b = cm.b;
				if (!noLight) {
					const float *l = LV[i].getData();
					r = (int)(r * l[0]); g = (int)(g * l[1]); b = (int)(b * l[2]);
				}
				D[i] = ((uint32_t)clamp255(r) << 16) | ((uint32_t)clamp255(g) << 8) | (uint32_t)clamp255(b);
			}
			mm->_dcRgbGen[k] = key;
			g_emiColStat[0]++;
		} else {
			g_emiColStat[1]++;
		}
		RGB = &mm->_dcRgb[k][0];
		aBits = (uint32_t)clamp255(aConst) << 24;
	}
	if (shadow && nv > 0) { // aplat opaque de la couleur de l'ombre (GL : glColor4ub(ombre, 255))
		const Color &sc = _currentShadowArray->color;
		const uint32_t rgb = ((uint32_t)sc.getRed() << 16) | ((uint32_t)sc.getGreen() << 8) | (uint32_t)sc.getBlue();
		if (_shadowRgb.size() < nv || _shadowRgbVal != rgb || _shadowRgbN < nv) {
			if (_shadowRgb.size() < nv) _shadowRgb.resize(nv);
			for (uint i = 0; i < nv; i++) _shadowRgb[i] = rgb;
			_shadowRgbVal = rgb;
			_shadowRgbN = nv;
		}
		RGB = &_shadowRgb[0];
		aBits = 0xff000000u;
	}
#endif
	auto rawPush = [&](uint16 i) {
		const float *sc = XS + i * 4;
		if (dir && dpHave) { _hal->directVert(dp, false); dn++; } // le precedent ne termine pas la bande
		PvrRawVert &o = dir ? dp : ro[rn++];
		if (dir) { dpHave = true; dlen++; }
#ifdef EMI_DC
		// sommet de 32 octets = une ligne de cache, entierement ecrite : MOVCA.L la reserve sans la lire en memoire
		// (le tampon de l'image, 200 Ko, ne tient pas dans le cache : chaque sommet coutait une lecture de ligne)
		else shz_dcache_alloc_line(&o);
#endif
		o.flags = kPvrVtx;
		o.x = sc[0]; o.y = sc[1]; o.z = sc[2];
		const float *uv = TV + i * tvStride; // sans texture : lit deux zeros (pas de saut)
		o.u = uv[0]; o.v = uv[1];
#ifdef EMI_DC
		if (RGB) {
			o.argb = aBits | RGB[i];
		} else
#endif
		{
			ensureCol(i);
			o.argb = XC[i];
		}
		o.oargb = 0;
	};
	auto rawBrk = [&]() {
		if (dir) {
			if (dpHave) { _hal->directVert(dp, true); dn++; dpHave = false; } // dernier sommet de la bande : EOL
			if (dlen >= 3) dtris += dlen - 2;
			dlen = 0;
			return;
		}
		if (rn > rs) {
			ro[rn - 1].flags = kPvrVtxEol;
			if (rn - rs >= 3) rt += rn - rs - 2;
			rs = rn;
		}
	};
	auto rawSync = [&]() { if (ro && !dir) { _rawN = rn; _rawStart = rs; _rawTris = rt; } };
	auto dirEnd = [&]() { // fin de l'envoi direct (fin de face ou triangle a decouper)
		if (!dir) return;
		_strip.cut(rawBrk);
		g_emiFaceStat[3] += dn;
		_hal->directEnd((int)dn, (int)dtris);
		dir = false;
		ro = nullptr;
		dn = dlen = dtris = 0;
	};
	const uint16 *triIdx = indices;
	uint triCount = face->_faceLength;
#ifdef EMI_DC
	if (fast) {
		uint sqn = 0, sqt = 0; // patch stripdirect : sommets et triangles envoyes
		const uint16 *p = &face->_dcStrips[0];
		const uint16 *const pe = p + face->_dcStrips.size();
		uint npend = 0;
		const bool allOk = _xfAllOk;
		while (p < pe) {
			const uint len = *p++;
			uint32_t fa = 1u, fo = 0u; // drapeaux des sommets de la bande : tous devant (1), aucun aberrant (2)
			if (!allOk) { // patch allok : sinon tous les sommets du modele sont deja connus devant et sains
				for (uint k = 0; k < len; k++) {
					const uint32_t f = XU[p[k] * 4 + 3];
					fa &= f; fo |= f;
				}
			}
			if ((fa & 1u) && !(fo & 2u)) {
				if (sqd && RGB) { // patch sqfast : cas courant (couleurs du cache colcache)
					sqn = dcSqStrip(sqd, sqn, p, len, XU, (const char *)TV, tvStride ? ~0u : 0u, RGB, aBits);
					if (len >= 3) sqt += len - 2;
				} else if (sqd) {
					// sommet de 32 octets ecrit dans SQ0 / SQ1 en alternance puis envoye au TA (pref) ; dernier : EOL
					for (uint k = 0; k < len; k++) {
						const uint16 i = p[k];
						const uint32_t *sc = XU + i * 4;
						const uint32_t *uv = (const uint32_t *)(TV + i * tvStride);
						uint32_t argb;
						if (RGB) argb = aBits | RGB[i];
						else { ensureCol(i); argb = XC[i]; }
						uint32_t *d = sqd + ((sqn++ & 1) << 3);
						d[0] = k + 1 == len ? kPvrVtxEol : kPvrVtx;
						d[1] = sc[0]; d[2] = sc[1]; d[3] = sc[2];
						d[4] = uv[0]; d[5] = uv[1];
						d[6] = argb; d[7] = 0;
						__asm__ __volatile__("pref @%0" : : "r"(d) : "memory");
					}
					if (len >= 3) sqt += len - 2;
				} else {
					for (uint k = 0; k < len; k++)
						rawPush(p[k]);
					rawBrk();
				}
			} else {
				// bande coupee par le plan proche ou sommet aberrant (rare) : ses triangles, dans le sens d'origine
				// (un sur deux retourne dans la bande), repassent par le chemin general ci-dessous
				if (_pendTri.size() < (npend + len) * 3) _pendTri.resize((npend + len) * 3 + 48);
				for (uint j = 0; j + 2 < len; j++) {
					uint16 *o = &_pendTri[npend * 3];
					o[0] = p[j + (j & 1)]; o[1] = p[j + 1 - (j & 1)]; o[2] = p[j + 2];
					npend++;
				}
			}
			p += len;
		}
		if (sqd) {
			_hal->directEnd((int)sqn, (int)sqt);
			g_emiFaceStat[3] += sqn;
			sqd = nullptr;
		} else {
			rawSync();
			stripFlush(tex, blend);
		}
		if (!npend)
			return;
		triIdx = &_pendTri[0];
		triCount = npend;
		_raw = _hal->stripReserve(tex, blend, 3 * npend);
		_rawN = _rawStart = _rawTris = 0;
		ro = _raw;
		rn = rs = rt = 0;
	}
#endif
	for (uint t = 0; t < triCount; t++) {
		const uint16 id[3] = { triIdx[t * 3], triIdx[t * 3 + 1], triIdx[t * 3 + 2] };
		const uint16 *next = t + 1 < triCount ? &triIdx[(t + 1) * 3] : nullptr;
#ifdef EMI_DC
		// fiches du triangle suivant chargees d'avance (souvent deja la : bandes de sommets voisins)
		if (next) { SHZ_PREFETCH(XS + next[0] * 4); SHZ_PREFETCH(XS + next[1] * 4); SHZ_PREFETCH(XS + next[2] * 4); }
#endif
		const uint32_t f0 = XU[id[0] * 4 + 3], f1 = XU[id[1] * 4 + 3], f2 = XU[id[2] * 4 + 3];
		const uint32_t fl = f0 | f1 | f2;
		if (fl & 2u) { // sommet aberrant : triangle ecarte (compte dans PVRSTAT)
			g_emiFaceStat[5]++;
			if (ro) _strip.cut(rawBrk);
			else _strip.cut([&] { stripBreak(); });
			continue;
		}
		const bool allIn = (f0 & f1 & f2 & 1u) != 0; // positions deja calculees (passe du modele)
		if (!ro) { ensureCol(id[0]); ensureCol(id[1]); ensureCol(id[2]); } // chemin sans ecriture directe
		if (allIn) { // cas courant : triangle entierement devant la camera, sommets ecran deja calcules
			if (cull) {
				const float *s0 = XS + id[0] * 4, *s1 = XS + id[1] * 4, *s2 = XS + id[2] * 4;
				// meme test que PvrMath::isFrontFacing, directement sur les positions ecran en cache
				const float cross = (s1[0] - s0[0]) * (s2[1] - s0[1]) - (s1[1] - s0[1]) * (s2[0] - s0[0]);
				if (!(cross > 0.f)) {
					nBack++;
					if (ro) _strip.cut(rawBrk);
					else _strip.cut([&] { stripBreak(); });
					continue;
				}
			}
			// Bande de triangles (PvrMath::StripBuilder) : 1 sommet de plus (32 octets) par triangle qui prolonge
			// la bande, au lieu de 3.
			if (ro) _strip.add(id, next, rawPush, rawBrk);
			else _strip.add(id, next, [&](uint16 i) { stripPush(model, i, textured); }, [&] { stripBreak(); });
			continue;
		}
		const bool wasDir = dir;
		dirEnd();
		rawSync();
		stripFlush(tex, blend); // triangle coupe : on garde l'ordre de dessin
		ro = nullptr;
		// Triangle coupe par le plan proche (rare) : chemin general avec decoupage.
		PvrMath::ClipVert cv[3];
		for (int k = 0; k < 3; k++) {
			const uint16 index = id[k];
			ensureCol(index);
			// position de decoupage recalculee (patch facefast : plus gardee par sommet)
			const float *vp = model->_drawVertices[index].getData(), *M = _mvp;
			PvrMath::ClipVert &c = cv[k];
			c.x = M[0] * vp[0] + M[4] * vp[1] + M[8] * vp[2] + M[12];
			c.y = M[1] * vp[0] + M[5] * vp[1] + M[9] * vp[2] + M[13];
			c.z = M[2] * vp[0] + M[6] * vp[1] + M[10] * vp[2] + M[14];
			c.w = M[3] * vp[0] + M[7] * vp[1] + M[11] * vp[2] + M[15];
			if (textured) { c.u = model->_texVerts[index].getX(); c.v = model->_texVerts[index].getY(); }
			else { c.u = c.v = 0.f; }
			const uint32_t col = _xfCol[index];
			c.a = (float)(col >> 24); c.r = (float)((col >> 16) & 255); c.g = (float)((col >> 8) & 255); c.b = (float)(col & 255);
		}
		PvrMath::ClipVert poly[4];
		const int n = PvrMath::clipNear(cv, poly, nearW);
		if (n < 3)
			continue;
		PvrMath::ScreenVert sv[4];
		for (int k = 0; k < n; k++)
			sv[k] = PvrMath::toScreen(poly[k], _screenWidth, _screenHeight);
		for (int tri = 0; tri + 2 < n; tri++) { // eventail : 1 ou 2 triangles
			const PvrMath::ScreenVert tv[3] = { sv[0], sv[tri + 1], sv[tri + 2] };
			if (_cullFaces && !PvrMath::isFrontFacing(tv[0], tv[1], tv[2]))
				continue;
			_hal->drawTri(tex, tv, blend);
		}
		if (t + 1 < triCount && wasDir && _hal->directBegin(tex, blend)) { // suite de la face en direct
			dir = true;
			ro = &dp;
			dpHave = false;
			continue;
		}
		if (t + 1 < triCount) { // suite de la face : nouvelle reservation apres ce triangle
			_raw = _hal->stripReserve(tex, blend, 3 * (triCount - t - 1));
			_rawN = _rawStart = _rawTris = 0;
			ro = _raw;
			rn = rs = rt = 0;
		}
	}
	dirEnd();
	rawSync();
	g_emiFaceStat[1] += nBack;
	stripFlush(tex, blend);
}

// ---- Bandes de triangles des modeles EMI (voir drawEMIModelFace) ----
#ifdef EMI_DC
// Patch facestrips : bandes de la face dans l'ordre des triangles (deja ranges par tools/emi_meshstrip.py), sens de
// chaque triangle conserve (le triangle j d'une bande est (s[j], s[j+1], s[j+2]) si j est pair, (s[j+1], s[j],
// s[j+2]) sinon, comme le lit le PVR) : resultat [longueur, indices...] a la suite.
void GfxPVR::buildFaceStrips(const EMIMeshFace *face, const uint16 *idx) {
	Common::Array<uint16> &out = face->_dcStrips;
	const uint n = face->_faceLength;
	out.clear();
	out.reserve(n * 2 + 8);
	uint32 total = 0;
	// sommet x tel que (a, b, x) soit le triangle u a une rotation pres ; 0xffff si u n'a pas l'arete orientee (a, b)
	auto third = [](const uint16 *u, uint16 a, uint16 b) -> uint32 {
		for (int k = 0; k < 3; k++)
			if (u[k] == a && u[(k + 1) % 3] == b)
				return u[(k + 2) % 3];
		return 0xffffu;
	};
	uint t = 0;
	while (t < n) {
		const uint16 *T = &idx[t * 3];
		// rotation de depart : l'arete (s1, s2) partagee (en sens inverse) avec le triangle suivant, s'il y en a un
		int r = 0;
		if (t + 1 < n) {
			const uint16 *U = &idx[(t + 1) * 3];
			for (int k = 0; k < 3; k++)
				if (third(U, T[(k + 2) % 3], T[(k + 1) % 3]) != 0xffffu) { r = k; break; }
		}
		const uint lenPos = out.size();
		out.push_back(0);
		out.push_back(T[r]); out.push_back(T[(r + 1) % 3]); out.push_back(T[(r + 2) % 3]);
		uint len = 3;
		t++;
		while (t < n && len < 0xfff0u) {
			const uint16 *U = &idx[t * 3];
			const uint16 pv = out[out.size() - 2], qv = out[out.size() - 1];
			const bool even = ((len - 2) & 1) == 0; // indice du triangle ajoute = len - 2
			const uint32 x = even ? third(U, pv, qv) : third(U, qv, pv);
			if (x == 0xffffu || x == pv || x == qv)
				break;
			out.push_back((uint16)x);
			len++;
			t++;
		}
		out[lenPos] = (uint16)len;
		total += len;
	}
	face->_dcStripVerts = total ? total : 1;
}
#endif

void GfxPVR::stripPush(const EMIModel *model, uint16 index, bool textured) {
	if (_raw) {
		const float *s = _xfS4 + index * 4;
		PvrRawVert &o = _raw[_rawN++];
		o.flags = kPvrVtx;
		o.x = s[0]; o.y = s[1]; o.z = s[2];
		if (textured) { const float *uv = model->_texVerts[index].getData(); o.u = uv[0]; o.v = uv[1]; }
		else { o.u = o.v = 0.f; }
		o.argb = _xfCol[index];
		o.oargb = 0;
		return;
	}
	if (_stripN >= _stripV.size()) { _stripV.resize(_stripV.size() * 2 + 96); _stripEol.resize(_stripV.size()); }
	const float *s = _xfS4 + index * 4;
	PvrMath::ScreenVert &v = _stripV[_stripN];
	v.x = s[0]; v.y = s[1]; v.z = s[2];
	if (textured) { const float *uv = model->_texVerts[index].getData(); v.u = uv[0]; v.v = uv[1]; }
	else { v.u = v.v = 0.f; }
	v.argb = _xfCol[index];
	_stripEol[_stripN] = 0;
	_stripN++;
}

void GfxPVR::stripBreak() {
	if (_raw) {
		if (_rawN > _rawStart) {
			_raw[_rawN - 1].flags = kPvrVtxEol;
			if (_rawN - _rawStart >= 3) _rawTris += _rawN - _rawStart - 2;
			_rawStart = _rawN;
		}
		return;
	}
	if (_stripN > 0) _stripEol[_stripN - 1] = 1;
}

void GfxPVR::stripFlush(uint32_t tex, bool blend) {
	_strip.cut([&] { stripBreak(); });
	if (_raw) {
		g_emiFaceStat[3] += _rawN;
		_hal->stripCommit((int)_rawN, (int)_rawTris);
		_raw = nullptr;
		_rawN = _rawStart = _rawTris = 0;
		return;
	}
	if (_stripN >= 3) {
		g_emiFaceStat[3] += _stripN;
#ifdef EMI_DC
		const unsigned long long t0 = emiMicros();
#endif
		_hal->drawStrips(tex, &_stripV[0], &_stripEol[0], (int)_stripN, blend);
#ifdef EMI_DC
		g_emiFaceStat[4] += (uint32_t)(emiMicros() - t0);
#endif
	}
	_stripN = 0;
}

void GfxPVR::drawModelFace(const Mesh *mesh, const MeshFace *face) {
	// TODO(PVR)
	(void)mesh;
	(void)face;
}

void GfxPVR::drawSprite(const Sprite *sprite) {
	// Meme geometrie que GfxTinyGL::drawSprite (EMI) : rotation = lacet de l'acteur seul, translation = celle de la
	// modelview courante, puis decalage du sprite. Sert aux transitions de l'intro (copies d'ecran "specialty"
	// zoomees/tournees), aux menus et a de nombreux effets.
	if (!_hal || g_grim->getGameType() != GType_MONKEY4 || !_currentActor || !_curTex)
		return; // sans texture (specialty pas encore creee) : rien plutot qu'un aplat blanc
	const PvrMath::Mat4 &mv = _ms.modelview(), &pr = _ms.projection();
	Math::Matrix4 act;
	act.buildAroundZ(_currentActor->getYaw());
	act.transpose();
	PvrMath::Mat4 m;
	memcpy(m.m, act.getData(), sizeof m.m);
	m.m[12] = mv.m[12]; m.m[13] = mv.m[13]; m.m[14] = mv.m[14];
	m = PvrMath::mul(m, PvrMath::translation(sprite->_pos.x(), sprite->_pos.y(), -sprite->_pos.z()));
	const float hw = sprite->_width / 2, hh = sprite->_height / 2;
	static const float vx[4] = { -1.0f, 1.0f, 1.0f, -1.0f };
	static const float vy[4] = { 1.0f, 1.0f, -1.0f, -1.0f };
	PvrMath::ClipVert cv[4];
	for (int i = 0; i < 4; i++) {
		cv[i] = PvrMath::toClip(m, pr, vx[i] * hw, vy[i] * hh, 0.f);
		cv[i].u = sprite->_texCoordX[i];
		cv[i].v = sprite->_texCoordY[i];
		cv[i].r = (float)sprite->_red[i];
		cv[i].g = (float)sprite->_green[i];
		cv[i].b = (float)sprite->_blue[i];
		cv[i].a = sprite->_alpha[i] * _alpha;
	}
	const int mode = (sprite->_flags1 & Sprite::BlendAdditive) ? 2 : 1;
	const bool depth = (sprite->_flags2 & Sprite::DepthTest) != 0;
	const float nearW = 0.01f;
	// Deux triangles (0,1,2) et (0,2,3), decoupes au plan proche si besoin.
	static const int idx[2][3] = { { 0, 1, 2 }, { 0, 2, 3 } };
	for (int t = 0; t < 2; t++) {
		PvrMath::ClipVert tri[3] = { cv[idx[t][0]], cv[idx[t][1]], cv[idx[t][2]] };
		PvrMath::ClipVert poly[4];
		const int n = PvrMath::clipNear(tri, poly, nearW);
		if (n < 3)
			continue;
		PvrMath::ScreenVert sv[4];
		for (int k = 0; k < n; k++)
			sv[k] = PvrMath::toScreen(poly[k], _screenWidth, _screenHeight);
		for (int f = 0; f + 2 < n; f++) {
			const PvrMath::ScreenVert tv[3] = { sv[0], sv[f + 1], sv[f + 2] };
			_hal->drawTriMode(_curTex, tv, mode, depth);
		}
	}
	emi_gfx_cnt[7]++;
}

void GfxPVR::enableLights() {
	_lightsOn = true;
}

void GfxPVR::disableLights() {
	_lightsOn = false;
}

// Reduction 2x2 (moyenne de 4 pixels, alpha compris) : moins de crenelage qu'un plus proche voisin.
static uint8 *halveRGBA(const uint8 *src, int sw, int sh, int bpp) {
	const int dw = sw / 2, dh = sh / 2;
	uint8 *d = (uint8 *)malloc((size_t)dw * dh * bpp);
	if (!d)
		return nullptr;
	for (int y = 0; y < dh; y++) {
		const uint8 *r0 = src + (size_t)(2 * y) * sw * bpp, *r1 = r0 + (size_t)sw * bpp;
		uint8 *o = d + (size_t)y * dw * bpp;
		for (int x = 0; x < dw; x++, r0 += 2 * bpp, r1 += 2 * bpp, o += bpp)
			for (int c = 0; c < bpp; c++)
				o[c] = (uint8)((r0[c] + r0[bpp + c] + r1[c] + r1[bpp + c] + 2) >> 2);
	}
	return d;
}

// Une ligne de texture 16 bits depuis l'image RGB/RGBA 8 bits (plus proche voisin : meme resultat que
// resizeNearest16 apres conversion a la taille source)
struct DcTexRows { const uint8 *data; int sw, sh, dw, dh, bpp; bool soft; };
static void dcTexRow(void *ctx, int y, uint16_t *out) {
	const DcTexRows &r = *(const DcTexRows *)ctx;
	const uint8 *row = r.data + (size_t)(y * r.sh / r.dh) * r.sw * r.bpp;
	for (int x = 0; x < r.dw; x++) {
		const uint8 *px = row + (size_t)(x * r.sw / r.dw) * r.bpp;
		if (r.bpp == 4) {
			const uint32_t p = (uint32_t)px[0] | ((uint32_t)px[1] << 8) | ((uint32_t)px[2] << 16) | ((uint32_t)px[3] << 24);
			out[x] = r.soft ? PvrTex::rgba8888_to_argb4444(p) : PvrTex::rgba8888_to_argb1555(p);
		} else {
			out[x] = PvrTex::rgb888_to_rgb565(px[0], px[1], px[2]);
		}
	}
}

void GfxPVR::createTexture(Texture *texture, const uint8 *data, const CMap *cmap, bool clamp) {
	emi_gfx_cnt[5]++;
	// Textures 3D EMI (acteurs, objets) : RGB/RGBA 8 bits -> PVR 16 bits twiddled.
	// TODO(PVR) : palettes Grim (cmap != nullptr), mipmaps, compression VQ.
	uint32_t *id = new uint32_t[1];
	id[0] = 0;
	texture->_texture = id;
	if (!_hal || cmap || !data || texture->_width <= 0 || texture->_height <= 0)
		return;
	int sw = texture->_width, sh = texture->_height;
	const int bpp = texture->_bpp == 4 ? 4 : 3;
	uint8 *half = nullptr;
	if (g_emiTexHalf && sw >= 16 && sh >= 16 && !(sw & 1) && !(sh & 1)) {
		half = halveRGBA(data, sw, sh, bpp);
		if (half) {
			g_emiTexHalfCount++;
			g_emiTexHalfSaved += (uint32_t)(sw * sh - (sw / 2) * (sh / 2)) * 2;
			data = half;
			sw /= 2;
			sh /= 2;
		}
	}
	PvrTex::Fmt fmt = (bpp == 4) ? PvrTex::ARGB1555 : PvrTex::RGB565;
	bool soft = false;
	if (bpp == 4) {
		for (int i = 0; i < sw * sh && !soft; i++) { uint8 a = data[i * 4 + 3]; if (a > 8 && a < 247) soft = true; }
		if (soft) fmt = PvrTex::ARGB4444;
		texture->_hasAlpha = true;
	}
	int dw = PvrTex::isPow2(sw) ? sw : PvrTex::nearestPow2(sw);
	int dh = PvrTex::isPow2(sh) ? sh : PvrTex::nearestPow2(sh);
	if (dw > 1024) dw = 1024;
	if (dh > 1024) dh = 1024;
	// Le PVR ne connait pas de texture de moins de 8 texels de cote (codage de la taille : log2 - 3). Une texture
	// 4x4 (fx/shi/water_table.tga, l'eau du port) etait declaree avec une taille fausse : le PVR lisait la VRAM des
	// textures voisines (taches de couleur, morceaux de texte sur l'eau). Agrandie au plus proche voisin.
	if (dw < 8) dw = 8;
	if (dh < 8) dh = 8;
	// 01/12 : convertie ligne par ligne (plus proche voisin si la taille change) en ecrivant la VRAM, sans tampon de
	// la taille de la texture (journal : textures 128x128 de Guybrush refusees faute d'un bloc de 32 Ko apres un
	// chargement, 3 Mo libres mais morceles : personnage invisible)
	DcTexRows rc = { data, sw, sh, dw, dh, bpp, soft };
	id[0] = _hal->texCreateFromRows(dw, dh, fmt, dcTexRow, &rc);
	if (id[0]) {
		_hal->texSetCategory(id[0], (g_emiTexHalf || half) ? PvrHal::kCatAnim : PvrHal::kCatModel);
		// Texture non repetee (sprites, effets, decalcomanies) : UV bornees aux bords. Sans cela, le filtrage
		// bilineaire du PVR (mode repetition) melangeait sur les bords du quad les texels du bord oppose : traits fins
		// le long des bords des sprites a fond transparent (autour du crane du ScummBar, pres d'Otis...).
		if (clamp)
			_hal->texSetClamp(id[0]);
	}
	if (!id[0]) { // texture refusee (RAM ou VRAM) : rien ne s'affichera a sa place
		static int nfail = 0;
		if (nfail < 20) {
			nfail++;
			fprintf(stderr, "PVR texture %dx%d refusee (VRAM), VRAM utilisee %u Ko\n", dw, dh,
				(unsigned)(_hal->vramUsed() >> 10));
		}
	}
	free(half);
}

// Patch animvq. Fichier .pvq (tools/emi_animvq.py) : en-tete de 32 octets ('PVQ1', largeur, hauteur en uint16, format
// PvrTex::Fmt, texture avec alpha, 22 octets nuls), puis les donnees VQ telles qu'en VRAM (2048 + w*h/4 octets).
// Memes dimensions que le TGA exigees (sinon donnees d'une autre version : le TGA sert).
bool GfxPVR::createTextureVq(Texture *texture, const uint8 *pvq, uint32 size, bool clamp) {
	if (!_hal || !pvq || size < 32 || memcmp(pvq, "PVQ1", 4) != 0)
		return false;
	const int w = pvq[4] | (pvq[5] << 8), h = pvq[6] | (pvq[7] << 8), fmt = pvq[8];
	const uint32 bytes = 2048 + (uint32)w * h / 4;
	if (w != texture->_width || h != texture->_height || fmt > (int)PvrTex::ARGB4444 || size != 32 + bytes) {
		g_emiTexVqFail++;
		return false;
	}
	// pvr_txr_load : source alignee sur 32 octets (store queues)
	void *buf = aligned_alloc(32, (bytes + 31) & ~31u);
	if (!buf)
		return false;
	memcpy(buf, pvq + 32, bytes);
	const uint32_t id = _hal->texCreateVq(w, h, (PvrTex::Fmt)fmt, buf, bytes);
	free(buf);
	if (!id) {
		g_emiTexVqFail++;
		return false;
	}
	if (clamp)
		_hal->texSetClamp(id);
	uint32_t *ids = new uint32_t[1];
	ids[0] = id;
	texture->_texture = ids;
	texture->_hasAlpha = pvq[9] != 0;
	texture->_bpp = texture->_hasAlpha ? 4 : 3;
	g_emiTexVqCount++;
	g_emiTexVqSaved += (uint32_t)w * h * 2 - bytes;
	return true;
}

#ifdef EMI_DC
bool emiCreateTextureVq(Texture *texture, const uint8 *pvq, uint32 size, bool clamp) { // material.cpp (patch animvq)
	return g_driver && static_cast<GfxPVR *>(g_driver)->createTextureVq(texture, pvq, size, clamp);
}
#endif

void GfxPVR::selectTexture(const Texture *texture) {
	const uint32_t *id = texture ? (const uint32_t *)texture->_texture : nullptr;
	_curTex = id ? id[0] : 0;
	_curTexAlpha = texture && texture->_hasAlpha && g_grim->getGameType() == GType_MONKEY4;
}

void GfxPVR::destroyTexture(Texture *texture) {
	uint32_t *id = (uint32_t *)texture->_texture;
	if (id && _hal)
		_hal->texDestroy(id[0]);
	delete[] id;
	texture->_texture = nullptr;
}

// Patch tilvq : tuile de decor en VQ precalculee (<decor>.tvq, tools/emi_tilvq.py), si l'outil l'a retenue (quasi
// identique a la tuile 16 bits) et si 16 texels de controle de la tuile lue correspondent (sinon : autre .til, la
// tuile part en 16 bits). Table du dernier decor gardee (en-tete + 72 octets par tuile).
uint32_t GfxPVR::uploadTileVq(const Graphics::Surface &s, const char *name, int tileNo) {
	static Common::String s_name;
	static uint8 *s_table = nullptr;
	static uint32 s_n = 0;
	static uint8 s_buf[2048 + 256 * 256 / 4] __attribute__((aligned(32)));
	const int bytesPx = s.format.bytesPerPixel;
	if (!_hal || !name || tileNo < 0 || s.w < 256 || s.h < 256 || (bytesPx != 2 && bytesPx != 4))
		return 0;
	Common::String tvq(name);
	if (tvq.size() < 5 || !tvq.hasSuffixIgnoreCase(".til"))
		return 0;
	tvq = Common::String(tvq.c_str(), tvq.size() - 4) + ".tvq";
	if (tvq != s_name) {
		s_name = tvq;
		free(s_table);
		s_table = nullptr;
		s_n = 0;
		Common::SeekableReadStream *f = g_resourceloader->openNewStreamFile(tvq.c_str());
		if (f) {
			uint8 hdr[32];
			if (f->read(hdr, 32) == 32 && memcmp(hdr, "TVQ1", 4) == 0) {
				const uint32 n = hdr[4] | (hdr[5] << 8);
				s_table = (uint8 *)malloc(n * 72 + 1);
				if (s_table && f->read(s_table, n * 72) == n * 72)
					s_n = n;
			}
			delete f;
		}
	}
	if (!s_table || (uint32)tileNo >= s_n)
		return 0;
	const uint8 *e = s_table + tileNo * 72;
	const uint32 off = e[0] | (e[1] << 8) | (e[2] << 16) | ((uint32)e[3] << 24);
	const int fmt = e[4];
	if (!off || fmt > (int)PvrTex::ARGB4444)
		return 0;
	for (int k = 0; k < 16; k++) {
		const uint32 idx = e[8 + 4 * k] | (e[9 + 4 * k] << 8), want = e[10 + 4 * k] | (e[11 + 4 * k] << 8);
		const int x = idx & 255, y = idx >> 8;
		uint16_t got;
		if (bytesPx == 2)
			got = PvrTex::abgr1555_to_argb1555(*(const uint16 *)s.getBasePtr(x, y));
		else {
			const uint32 p = *(const uint32 *)s.getBasePtr(x, y);
			got = fmt == (int)PvrTex::ARGB4444 ? PvrTex::rgba8888_to_argb4444(p) : PvrTex::rgba8888_to_argb1555(p);
		}
		if (got != want) {
			if (g_emiTileVqMismatch++ < 8)
				fprintf(stderr, "PVR decor %s tuile %d : texels differents de ceux du .tvq, tuile en 16 bits\n", name, tileNo);
			return 0;
		}
	}
	Common::SeekableReadStream *f = g_resourceloader->openNewStreamFile(s_name.c_str());
	if (!f)
		return 0;
	const bool ok = f->seek(off) && f->read(s_buf, sizeof s_buf) == sizeof s_buf;
	delete f;
	if (!ok)
		return 0;
	const uint32_t id = _hal->texCreateVq(256, 256, (PvrTex::Fmt)fmt, s_buf, sizeof s_buf);
	if (id) {
		g_emiTileVqCount++;
		g_emiTileVqSaved += 256 * 256 * 2 - (uint32)sizeof s_buf;
	}
	return id;
}

uint32_t GfxPVR::uploadTile(const Graphics::Surface &s, const char *name, int index, int count, int tileNo) {
	if (!_hal || !s.getPixels())
		return 0;
	if (const uint32_t vid = uploadTileVq(s, name, tileNo)) {
		_hal->texSetEvictable(vid);
		_hal->texSetCategory(vid, PvrHal::kCatDecor);
		_hal->texSetNearest(vid);
		if (index == 0) fprintf(stderr, "PVR bitmap %s %d tuiles (%dx%d, %d bits, VQ precalculee pour une partie)\n", name, count, s.w, s.h, s.format.bytesPerPixel * 8);
		return vid;
	}
	// Conversion et twiddle en une passe (tables de positions) : plus de tampon intermediaire ni de memset quand la
	// tuile est pleine (cas courant), plus de division par pixel.
	static uint16_t tw[256 * 256];
	static uint32_t col[256], rowT[256];
	static bool tabOk = false;
	if (!tabOk) { PvrTex::twiddleTables(col, rowT, 256, 256); tabOk = true; }
	PvrTex::Fmt fmt = PvrTex::ARGB1555;
	const int w = s.w < 256 ? s.w : 256, h = s.h < 256 ? s.h : 256;
	if (w < 256 || h < 256) memset(tw, 0, sizeof tw);
	if (s.format.bytesPerPixel == 2) {
		for (int y = 0; y < h; y++) {
			const uint16 *row = (const uint16 *)s.getBasePtr(0, y);
			const uint32_t ry = rowT[y];
			for (int x = 0; x < w; x++) tw[col[x] | ry] = PvrTex::abgr1555_to_argb1555(row[x]);
		}
	} else {
		bool soft = false;
		for (int y = 0; y < h && !soft; y++) {
			const uint32 *row = (const uint32 *)s.getBasePtr(0, y);
			for (int x = 0; x < w; x++) { uint32 a = row[x] >> 24; if (a > 8 && a < 247) { soft = true; break; } }
		}
		fmt = soft ? PvrTex::ARGB4444 : PvrTex::ARGB1555;
		for (int y = 0; y < h; y++) {
			const uint32 *row = (const uint32 *)s.getBasePtr(0, y);
			const uint32_t ry = rowT[y];
			if (soft) for (int x = 0; x < w; x++) tw[col[x] | ry] = PvrTex::rgba8888_to_argb4444(row[x]);
			else for (int x = 0; x < w; x++) tw[col[x] | ry] = PvrTex::rgba8888_to_argb1555(row[x]);
		}
	}
	const uint32_t id = _hal->texCreate(256, 256, fmt, tw);
	_hal->texSetEvictable(id);
	_hal->texSetCategory(id, PvrHal::kCatDecor);
	// Decor dessine pixel pour pixel (640x480, sans agrandissement) : echantillonnage au plus proche, comme TinyGL.
	// Une tuile 256x256 contient plusieurs morceaux du decor colles cote a cote ; en bilineaire, le bord de chaque
	// rectangle melangeait les pixels du morceau voisin -> traits fins droits, interrompus, aux couleurs etrangeres,
	// caches par les personnages (vus devant le manoir et au ScummBar).
	_hal->texSetNearest(id);
	if (index == 0) fprintf(stderr, "PVR bitmap %s %d tuiles (%dx%d, %d bits)\n", name, count, s.w, s.h, s.format.bytesPerPixel * 8);
	if (!id) fprintf(stderr, "PVR bitmap %s : tuile %d sans texture (VRAM pleine)\n", name, index);
	return id;
}

void GfxPVR::createBitmap(BitmapData *bitmap) {
	// Decors EMI : tuiles 256x256 -> une texture PVR 16 bits twiddled par tuile.
	// Deja fait pendant la lecture du .til (pvrTileUpload) : rien a refaire.
	if (bitmap->_texIds)
		return;
	uint32_t *ids = new uint32_t[bitmap->_numImages];
	bitmap->_texIds = (void *)ids;
	// Bitmaps construits depuis une Surface (captures d'ecran pour les sauvegardes) : jamais affiches
	// (pas de _texc), donc pas de texture PVR ; leurs pixels doivent rester en RAM (storeSaveGameImage les lit et les convertit).
	if (bitmap->_format != 1 || !_hal || bitmap->_fname == "screenshot") {
		// TODO(PVR) : bitmaps Grim (format != 1) et splash TGA non tuile (non utilises par EMI sauf ecran PS2)
		for (int i = 0; i < bitmap->_numImages; i++) ids[i] = 0;
		return;
	}
	for (int i = 0; i < bitmap->_numImages; i++) {
		const Graphics::Surface &s = bitmap->getImageData(i);
		ids[i] = uploadTile(s, bitmap->_fname.c_str(), i, bitmap->_numImages, i);
		// La copie CPU (jusqu'a 256 Ko par tuile en 32 bits) n'est plus utile : c'est le gros gain memoire.
		bitmap->_data[i].free();
	}
}

// Les tuiles de decor sont evincees quand la VRAM manque (les plus anciennement dessinees : decor d'un autre
// plan de la scene, d'une scene precedente...). Leur copie en RAM n'existe plus (envoyees pendant la lecture du
// .til) : si on revient a ce decor, elles etaient dessinees en noir. On relit ici les tuiles manquantes dans le
// fichier (meme lecture que BitmapData::loadTile).
void GfxPVR::reloadEvictedTiles(BitmapData *bitmap) {
	uint32_t *ids = (uint32_t *)bitmap->_texIds;
	if (!_hal || !ids || bitmap->_format != 1 || bitmap->_numImages <= 0)
		return;
	int missing = 0;
	for (int i = 0; i < bitmap->_numImages; i++)
		if (ids[i] && !_hal->texResident(ids[i])) missing++;
	if (!missing)
		return;
	// les tuiles encore presentes de ce decor ne doivent pas etre evincees pour faire de la place aux autres
	for (int i = 0; i < bitmap->_numImages; i++)
		if (ids[i] && _hal->texResident(ids[i])) _hal->texTouch(ids[i]);
	Common::SeekableReadStream *o = g_resourceloader->openNewStreamFile(bitmap->_fname.c_str());
	if (!o) {
		fprintf(stderr, "PVR bitmap %s : %d tuile(s) evincee(s), fichier introuvable\n", bitmap->_fname.c_str(), missing);
		return;
	}
	o->readUint32LE();
	const uint32 bmoffset = o->readUint32LE();
	const uint32 numCoords = o->readUint32LE(), numLayers = o->readUint32LE(), numVerts = o->readUint32LE();
	o->seek(16 + numCoords * 16 + numLayers * 8 + numVerts * 12 + 16, SEEK_CUR);
	const uint32 numImages = o->readUint32LE();
	o->seek(16, SEEK_CUR);
	const uint32 bpp = o->readUint32LE();
	o->seek(bmoffset + 128);
	const int fw = (int)o->readUint32LE(), fh = (int)o->readUint32LE();
	o->seek(-8, SEEK_CUR);
	const int bytes = bpp / 8;
	if ((bytes != 2 && bytes != 4) || fw <= 0 || fh <= 0 || (int)numImages != bitmap->_numImages) {
		fprintf(stderr, "PVR bitmap %s : en-tete inattendu, tuiles non rechargees\n", bitmap->_fname.c_str());
		delete o;
		return;
	}
	static uint32 s_tile[256 * 256];
	const Graphics::PixelFormat f16(2, 5, 5, 5, 1, 0, 5, 10, 15);
	const Graphics::PixelFormat f32 = Graphics::PixelFormat::createFormatRGBA32();
	const int32 tileBytes = 8 + fw * fh * bytes;
	const int64 base = o->pos();
	int done = 0;
	for (int i = 0; i < bitmap->_numImages; i++) {
		if (!ids[i] || _hal->texResident(ids[i]))
			continue;
		o->seek(base + (int64)i * tileBytes + 8);
		Graphics::Surface tile;
		tile.init(256, 256, 256 * bytes, s_tile, bytes == 2 ? f16 : f32);
		if (fw < 256 || fh < 256)
			memset(s_tile, 0, sizeof(s_tile));
		uint8 *d = (uint8 *)s_tile;
		const int rw = MIN<int>(fw, 256) * bytes;
		for (int y = 0; y < fh && y < 256; y++, d += tile.pitch) {
			o->read(d, rw);
			if (fw > 256)
				o->skip((fw - 256) * bytes);
		}
		const uint32_t nid = uploadTile(tile, bitmap->_fname.c_str(), -1, bitmap->_numImages, i);
		if (nid) {
			_hal->texDestroy(ids[i]); // rend l'identifiant de la tuile evincee
			ids[i] = nid;
			done++;
		}
	}
	delete o;
	fprintf(stderr, "PVR bitmap %s : %d/%d tuile(s) evincee(s) rechargee(s)\n", bitmap->_fname.c_str(), done, missing);
}

static inline int pvrRound(float v) { return (int)(v >= 0.f ? v + 0.5f : v - 0.5f); }

// pvr_hal_kos.cpp : trace image par image des changements de decor (journal du 01/12, ile de Lucre : la scene
// precedente et la nouvelle alternent 3-4 fois pendant 1-2 s sur la vraie console)
extern "C" void dcPvrTraceFrames(int n);
extern "C" bool dcPvrTracing();
extern "C" void dcPvrTraceBitmap(const char *name);

void GfxPVR::drawBitmap(const Bitmap *bitmap, int x, int y, uint32 layer) {
	// Meme geometrie que GfxTinyGL::drawBitmap (decors EMI en tuiles) ; sortie = quads PVR.
	emi_gfx_cnt[0]++;
	BitmapData *data = bitmap->_data;
	if (data && dcPvrTracing()) dcPvrTraceBitmap(data->_fname.c_str()); // trace des changements de decor
	if (!_hal || !data || !data->_texc) {
		emi_gfx_cnt[1]++;
		return;
	} // TODO(PVR) : bitmaps non tuiles
	reloadEvictedTiles(data);
	// decor a l'ecran (vignette de secours) : couche du fond (numLayers - 1, dessinee en premier ; la couche 0 est
	// le premier plan, souvent partielle)
	if (layer + 1 == data->_numLayers && _lastBg != data && bgThumbOf(data))
		_lastBg = data;
	const float *texc = data->_texc;
	const uint32_t *ids = (const uint32_t *)bitmap->getTexIds();
	if (layer >= data->_numLayers)
		return;
	const float tint = 1.0f - _dimLevel;
	const uint32_t c = 0xff000000u | ((uint32_t)(255 * tint) << 16) | ((uint32_t)(255 * tint) << 8) | (uint32_t)(255 * tint);
	const uint32 offset = data->_layers[layer]._offset;
	for (uint32 i = offset; i < offset + data->_layers[layer]._numImages; ++i) {
		const BitmapData::Vert &v = data->_verts[i];
		uint32 ntex = v._pos * 4;
		uint32 numRects = v._verts / 4;
		while (numRects-- > 0) {
			// Coordonnees du fichier telles quelles, comme le rendu OpenGL (et non tronquees comme TinyGL) :
			// texc[2..3] / [10..11] = coins de texture dans la tuile (0..1), texc[0..1] / [8..9] = coins ecran (-1..1).
			// Arrondis au pixel / texel le plus proche : la troncature (0.99609 * 256 = 254.99 -> 254) decalait la
			// source d'un texel, et le bord du rectangle montrait la colonne ou la ligne voisine dans la tuile (traits).
			const int dx1 = pvrRound(((texc[ntex + 0] + 1) * _screenWidth) / 2);
			const int dy1 = pvrRound(((1 - texc[ntex + 1]) * _screenHeight) / 2);
			const int dx2 = pvrRound(((texc[ntex + 8] + 1) * _screenWidth) / 2);
			const int dy2 = pvrRound(((1 - texc[ntex + 9]) * _screenHeight) / 2);
			const int su1 = pvrRound(texc[ntex + 2] * 256), sv1 = pvrRound(texc[ntex + 3] * 256);
			const int su2 = pvrRound(texc[ntex + 10] * 256), sv2 = pvrRound(texc[ntex + 11] * 256);
			PvrQuad q;
			q.tex = ids[v._texid];
			q.x = (float)(x + dx1); q.y = (float)(y + dy1);
			q.w = (float)(dx2 - dx1); q.h = (float)(dy2 - dy1);
			q.u0 = su1 / 256.0f; q.v0 = sv1 / 256.0f;
			q.u1 = su2 / 256.0f; q.v1 = sv2 / 256.0f;
			if (q.w <= 0.f || q.h <= 0.f) { ntex += 16; continue; }
			q.useDepth = false; q.z = 0.f; // ordre d'appel (peintre), comme TinyGL
			q.argb = c; q.blend = true;
			if (q.tex) _hal->drawQuad(q);
			ntex += 16;
		}
	}
}

void GfxPVR::destroyBitmap(BitmapData *bitmap) {
	uint32_t *ids = (uint32_t *)bitmap->_texIds;
	if (ids && _hal) {
		fprintf(stderr, "PVR bitmap libere %s\n", bitmap->_fname.c_str());
		dcPvrTraceFrames(120); // changement de decor : les images suivantes au journal (scene avant / apres qui alterne)
		for (int i = 0; i < bitmap->_numImages; i++) _hal->texDestroy(ids[i]);
	}
	delete[] ids;
	bitmap->_texIds = nullptr;
	for (uint i = 0; i < _bgThumbs.size(); i++)
		if (_bgThumbs[i].bmp == bitmap) {
			delete[] _bgThumbs[i].pix;
			_bgThumbs.remove_at(i);
			break;
		}
	if (_lastBg == bitmap)
		_lastBg = nullptr;
}

void GfxPVR::createFont(Font *font) {
	// TODO(PVR)
	(void)font;
}

void GfxPVR::destroyFont(Font *font) {
	// TODO(PVR)
	(void)font;
}

// Boutons de la manette dans les textes des menus (dc_menu.lua) : "{A}", "{B}", "{X}", "{Y}", "{L}", "{R}", "{Start}".
// Comme les icones de la version PS2 : chaque bouton est une petite image du bouton de la manette Dreamcast, dessinee
// ici (pas de fichier) : bouton rond en relief de sa couleur (A rouge, B bleu, X jaune, Y vert) portant sa lettre,
// gachette L/R grise aux coins arrondis, bouton Start triangulaire (pointe en haut) devant le mot "Start".
namespace {
struct PadMark { int x0, x1; int r, g, b; char kind; }; // kind : 'o' rond, 'r' gachette, 't' triangle (x0..x1 : place)
static uint16_t rgb555(int r, int g, int b) {
	r = r < 0 ? 0 : r > 255 ? 255 : r; g = g < 0 ? 0 : g > 255 ? 255 : g; b = b < 0 ? 0 : b > 255 ? 255 : b;
	return (uint16_t)(0x8000 | ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3));
}
// couleur du bouton eclairee : s < 1 assombrit, spec (0..1) tire vers le blanc
static uint16_t shade(const PadMark &k, float s, float spec) {
	const float r = k.r * s, g = k.g * s, b = k.b * s;
	return rgb555((int)(r + (255 - r) * spec), (int)(g + (255 - g) * spec), (int)(b + (255 - b) * spec));
}
// Rend la ligne a afficher (marques remplacees) et la liste des formes ; faux s'il n'y a aucune marque.
static bool padMarks(const Font *font, const Common::String &in, Common::String &out, PadMark *m, int &nm, int maxm, int triW) {
	nm = 0;
	if (!strchr(in.c_str(), '{')) return false;
	const int spW = font->getKernedStringLength(" ") > 0 ? font->getKernedStringLength(" ") : 4;
	out.clear();
	const char *c = in.c_str();
	while (*c) {
		const char *e = *c == '{' ? strchr(c, '}') : nullptr;
		if (e && e - c <= 6 && nm < maxm) {
			const Common::String name(c + 1, e - c - 1);
			int r = -1, g = 0, b = 0;
			char kind = 'o';
			if (name == "A") { r = 215; g = 35; b = 35; }
			else if (name == "B") { r = 35; g = 95; b = 215; }
			else if (name == "X") { r = 240; g = 195; b = 20; }
			else if (name == "Y") { r = 40; g = 165; b = 60; }
			else if (name == "L" || name == "R") { r = 125; g = 125; b = 135; kind = 'r'; }
			else if (name == "Start") { r = 175; g = 175; b = 185; kind = 't'; }
			else if (name == "Croix") { r = 120; g = 120; b = 130; kind = 'c'; } // croix directionnelle, sans texte
			if (r >= 0) {
				PadMark &k = m[nm++];
				k.r = r; k.g = g; k.b = b;
				k.kind = kind;
				if (kind == 't' || kind == 'c') {
					// triangle (devant le mot Start) ou croix (seule) dans des espaces
					k.x0 = font->getKernedStringLength(out);
					const int n = (triW + 4 + spW - 1) / spW;
					for (int i = 0; i < n; i++) out += ' ';
					k.x1 = font->getKernedStringLength(out);
					if (kind == 't') out += name;
				} else {
					out += ' ';
					k.x0 = font->getKernedStringLength(out);
					out += name;
					k.x1 = font->getKernedStringLength(out);
					out += ' ';
				}
				c = e + 1;
				continue;
			}
		}
		out += *c++;
	}
	return nm > 0;
}
// Dessine le bouton (pixels ecrases) ; top/bot : hauteur reelle des lettres du nom
static void padDraw(uint16_t *px, int texW, int w, int h, const PadMark &k, int top, int bot) {
	auto put = [&](int x, int y, uint16_t c) {
		if (x >= 0 && x < w && y >= 0 && y < h) px[y * texW + x] = c;
	};
	const float cy = (top + bot) * 0.5f;
	if (k.kind == 'c') {
		// croix directionnelle : deux bras gris en relief (degrade vertical, bord sombre), centre un peu creuse
		const float s = (float)(k.x1 - k.x0 - 4), arm = s * 0.36f, cx = (k.x0 + k.x1) * 0.5f;
		const float h = s * 0.5f, a = arm * 0.5f;
		for (int y = (int)(cy - h); y <= (int)(cy + h); y++)
			for (int x = (int)(cx - h); x <= (int)(cx + h); x++) {
				const float dx = fabsf(x + 0.5f - cx), dy = fabsf(y + 0.5f - cy);
				const bool in = (dx <= a && dy <= h) || (dy <= a && dx <= h);
				if (!in) continue;
				const bool rim = (dx <= a && dy > h - 1.3f) || (dy <= a && dx > h - 1.3f) ||
					(dx > a - 1.3f && dy > a) || (dy > a - 1.3f && dx > a);
				const float f = (y + 0.5f - (cy - h)) / (2 * h);
				const bool hub = dx < a * 0.55f && dy < a * 0.55f;
				put(x, y, rim ? shade(k, 0.45f, 0) : hub ? shade(k, 0.8f, 0) : shade(k, 1.3f - 0.5f * f, f < 0.2f ? 0.2f : 0));
			}
		return;
	}
	if (k.kind == 't') {
		// triangle plein pointe vers le haut, degrade du haut (clair) vers le bas, bord sombre
		const float tw = (float)(k.x1 - k.x0 - 4), th = tw * 0.85f;
		const float x0 = k.x0 + 2.0f, y0 = cy - th * 0.5f, xc = x0 + tw * 0.5f;
		for (int y = (int)y0; y <= (int)(y0 + th); y++) {
			const float f = (y + 0.5f - y0) / th, half = tw * 0.5f * f;
			for (int x = (int)(xc - half); x <= (int)(xc + half); x++) {
				const bool rim = y >= (int)(y0 + th) - 1 || x <= (int)(xc - half) || x >= (int)(xc + half);
				put(x, y, rim ? shade(k, 0.5f, 0) : shade(k, 1.15f - 0.4f * f, f < 0.35f ? 0.25f : 0));
			}
		}
		return;
	}
	const float cx = (k.x0 + k.x1) * 0.5f;
	const float hw = (k.x1 - k.x0) * 0.5f, hh = (bot - top) * 0.5f;
	if (k.kind == 'o') {
		// bouton rond en relief : eclairage d'une demi-sphere (lumiere en haut a gauche), reflet, bord sombre
		const float r = (hw > hh ? hw : hh) + 3.5f;
		for (int y = (int)(cy - r - 1); y <= (int)(cy + r + 1); y++)
			for (int x = (int)(cx - r - 1); x <= (int)(cx + r + 1); x++) {
				const float dx = (x + 0.5f - cx) / r, dy = (y + 0.5f - cy) / r, d2 = dx * dx + dy * dy;
				if (d2 > 1.0f) continue;
				if (d2 > (r - 1.3f) * (r - 1.3f) / (r * r)) { put(x, y, shade(k, 0.45f, 0)); continue; }
				const float nz = sqrtf(1.0f - d2);
				float lam = -0.45f * dx - 0.55f * dy + 0.70f * nz;
				if (lam < 0) lam = 0;
				float spec = lam * lam * lam * lam; spec *= spec; spec *= 0.55f; // reflet serre
				put(x, y, shade(k, 0.55f + 0.6f * lam, spec));
			}
	} else {
		// gachette : rectangle aux coins arrondis, degrade vertical, bord sombre
		const float ax = hw + 4.0f, ay = hh + 3.0f, rad = 3.5f;
		for (int y = (int)(cy - ay - 1); y <= (int)(cy + ay + 1); y++)
			for (int x = (int)(cx - ax - 1); x <= (int)(cx + ax + 1); x++) {
				float qx = fabsf(x + 0.5f - cx) - (ax - rad), qy = fabsf(y + 0.5f - cy) - (ay - rad);
				qx = qx < 0 ? 0 : qx; qy = qy < 0 ? 0 : qy;
				const float d = sqrtf(qx * qx + qy * qy);
				if (d > rad) continue;
				const float f = (y + 0.5f - (cy - ay)) / (2 * ay);
				put(x, y, d > rad - 1.3f ? shade(k, 0.5f, 0) : shade(k, 1.25f - 0.45f * f, f < 0.25f ? 0.2f : 0));
			}
	}
}
} // namespace

void GfxPVR::createTextObject(TextObject *text) {
	// Chaque ligne est rendue par Font::render (police bitmap ou TTF) dans une surface RGBA32 avec une couleur-cle,
	// puis convertie en texture PVR ARGB1555 (alpha 1 bit : la cle devient transparente) de taille puissance de 2.
	const int numLines = text->getNumLines();
	const Common::String *lines = text->getLines();
	const Font *font = text->getFont();
	const Color &fgColor = text->getFGColor();
	PvrTextLine *ud = textLinesNew(numLines);
	text->setUserData(ud);
	// police rendue en ARGB1555 (format de la texture) : surface 2 fois plus petite qu'en RGBA32 (RAM, journal du 27/11)
	const Graphics::PixelFormat fmt(2, 5, 5, 5, 1, 10, 5, 0, 15);
	uint32 key = fmt.RGBToColor(0, 255, 0);
	const uint32 black = fmt.RGBToColor(0, 0, 0);
	// Repliques en couleur sombre (bleu fonce surtout) : peu lisibles sur une tele, meme avec le contour noir (retour
	// du 06/12, ile de Jambalaya). Couleur melangee au blanc jusqu'a une luminance de 150 (sur 255) : la teinte reste.
	int fgR = fgColor.getRed(), fgG = fgColor.getGreen(), fgB = fgColor.getBlue();
	if (text->isSpeech()) {
		const int lum = (fgR * 299 + fgG * 587 + fgB * 114) / 1000;
		const int kMinLum = 150;
		if (lum < kMinLum) {
			const int num = kMinLum - lum, den = 255 - lum; // part de blanc
			fgR += (255 - fgR) * num / den;
			fgG += (255 - fgG) * num / den;
			fgB += (255 - fgB) * num / den;
		}
	}
	const uint32 color = fmt.RGBToColor(fgR, fgG, fgB);
	while (color == key || black == key)
		key += 1;
	s_textCacheHal = _hal;
	const uint32_t rgb = ((uint32_t)fgColor.getRed() << 16) | ((uint32_t)fgColor.getGreen() << 8) | fgColor.getBlue();
	for (int j = 0; j < numLines; j++) {
		PvrTextLine &l = ud[j];
		l.tex = 0; l.gen = 0; l.w = l.h = l.texW = l.texH = 0; l.xAdj = l.pad = 0;
		l.str = lines[j]; l.font = (const void *)font; l.color = rgb; l.speech = (int)text->isSpeech(); l.justify = text->getJustify();
		l.x = text->getLineX(j);
		l.y = text->getLineY(j);
		if (g_grim->getGameType() == GType_MONKEY4) {
			l.y -= font->getBaseOffsetY();
			if (l.y < 0) l.y = 0;
		}
		{ // ligne deja rendue a l'identique (cache) : texture reprise telle quelle
			int hit = -1;
			for (int i = 0; i < kTextCacheMax && _hal; i++) {
				const PvrTextCacheEnt &e = s_textCache[i];
				if (e.tex && e.font == (const void *)font && e.color == rgb && e.speech == (int)text->isSpeech() &&
				    e.justify == text->getJustify() && e.str == lines[j]) { hit = i; break; }
			}
			if (hit >= 0) {
				PvrTextCacheEnt &e = s_textCache[hit];
				const bool ours = _hal->texGen(e.tex) == e.gen;
				if (ours && _hal->texResident(e.tex)) {
					// "dessinee a cette image" : sinon, restee longtemps inutilisee dans le cache, elle etait la premiere
					// evincee par la prochaine allocation de l'image (VRAM pleine) et la ligne du menu disparaissait
					_hal->texTouch(e.tex);
					l.tex = e.tex; l.gen = e.gen; l.w = e.w; l.h = e.h; l.texW = e.texW; l.texH = e.texH;
					l.x += e.xAdj; l.xAdj = e.xAdj;
					l.y -= e.pad; l.pad = e.pad;
					s_textCacheBytes -= (uint32_t)e.texW * e.texH * 2;
					e.tex = 0; e.str.clear();
					g_emiTextCacheStat[0]++;
					continue;
				}
				if (ours) _hal->texDestroy(e.tex); // evincee par la HAL : identifiant rendu, ligne refaite
				else g_emiTextCacheStat[2]++;      // identifiant deja repris par une autre texture : on l'oublie
				s_textCacheBytes -= (uint32_t)e.texW * e.texH * 2;
				e.tex = 0; e.str.clear();
			}
			g_emiTextCacheStat[1]++;
		}
		const int lineX0 = l.x;
		Graphics::Surface buf;
		// boutons de la manette ({A} ...) : ligne rendue sans les accolades, formes ajoutees plus bas
		PadMark marks[8];
		int nMarks = 0;
		Common::String shown;
		const int fontH = font->getKernedHeight() > 0 ? font->getKernedHeight() : 16;
		if (padMarks(font, lines[j], shown, marks, nMarks, 8, fontH)) {
			const int dw = font->getKernedStringLength(shown) - font->getKernedStringLength(lines[j]);
			if (text->getJustify() == TextObject::CENTER) l.x -= dw / 2;
			else if (text->getJustify() == TextObject::RJUSTIFY) l.x -= dw;
			font->render(buf, shown, fmt, black, color, key);
		} else {
			font->render(buf, lines[j], fmt, black, color, key);
		}
		// Repliques (sous-titres en jeu et des cinematiques) : contour noir epaissi d'un pixel tout autour (plus
		// lisible sur une tele : le contour d'origine, d'un pixel, se perd en 480i) ; marge d'un pixel de chaque cote,
		// ligne decalee d'autant. Textes des menus : tels quels.
		const int pad = text->isSpeech() ? 1 : nMarks ? 5 : 0; // formes des boutons : 5 pixels de marge
		if (!buf.getPixels() && buf.w > 0 && buf.h > 0) {
			// surface de la police refusee (tas plein) : sans ce test, la police ecrivait et la ligne etait lue a
			// l'adresse 0 (ROM de la console) -> amas de pixels de couleur a la place du texte
			if (s_textLostLog < 12) {
				s_textLostLog++;
				fprintf(stderr, "PVR texte \"%.40s\" : RAM refusee pour la police (%dx%d)\n", lines[j].c_str(), buf.w, buf.h);
			}
			l.w = buf.w; l.h = buf.h; l.texW = 8; l.texH = 8; // ligne sans texture : nouvel essai dans 30 images
			l.xAdj = l.x - lineX0;
			buf.w = buf.h = 0;
			continue;
		}
		const int srcW = buf.w < 1022 ? buf.w : 1022, srcH = buf.h < 1022 ? buf.h : 1022;
		l.w = srcW + 2 * pad;
		l.h = srcH + 2 * pad;
		l.x -= pad;
		l.y -= pad;
		if (_hal && srcW > 0 && srcH > 0) {
			l.texW = PvrTex::ceilPow2(l.w, 8);
			l.texH = PvrTex::ceilPow2(l.h, 8);
			// image de la ligne a sa taille (pas a celle de la texture, puissance de 2) : jusqu'a 2 fois moins de RAM par
			// ligne (tas presque plein dans le menu des options : calloc refuse, ligne sans texture)
			const int PW = l.w;
			uint16_t *px = (uint16_t *)calloc((size_t)PW * l.h, 2);
			uint16_t *tw = nullptr; // plus de tampon twiddle : texCreateFromLinear ecrit directement en VRAM (log 009)
			if (px) {
				for (int y = 0; y < srcH; y++) {
					const uint16 *row = (const uint16 *)buf.getBasePtr(0, y);
					for (int x = 0; x < srcW; x++) {
						if (row[x] == key) continue; // transparent
						px[(y + pad) * PW + x + pad] = (uint16_t)(0x8000 | row[x]);
					}
				}
				// boutons : image du bouton dessinee par-dessus, puis la lettre du nom remise sur le bouton (claire sur un
				// bouton fonce, foncee sur le jaune), son contour dans la couleur sombre du bord
				for (int k = 0; k < nMarks; k++) {
					const PadMark &m0 = marks[k];
					int top = srcH, bot = -1;
					for (int y = 0; y < srcH; y++)
						for (int x = m0.x0; x < m0.x1 && x < srcW; x++)
							if (px[(y + pad) * PW + x + pad]) { if (y < top) top = y; if (y > bot) bot = y; }
					if (bot < top) { top = srcH / 4; bot = srcH * 3 / 4; }
					const int gx0 = m0.x0 + pad, gw = m0.x1 - m0.x0;
					uint16_t *glyph = m0.kind != 't' && m0.kind != 'c' && gw > 0 ? (uint16_t *)malloc((size_t)gw * l.h * 2) : nullptr;
					if (glyph)
						for (int y = 0; y < l.h; y++)
							for (int x = 0; x < gw; x++)
								glyph[y * gw + x] = gx0 + x < l.w ? px[y * PW + gx0 + x] : 0;
					PadMark mk = m0;
					mk.x0 += pad; mk.x1 += pad;
					padDraw(px, PW, l.w, l.h, mk, top + pad, bot + pad + 1);
					if (glyph) {
						const bool light = m0.r * 3 + m0.g * 6 + m0.b < 1500;
						const uint16_t fill = light ? rgb555(255, 255, 255) : rgb555(70, 45, 0);
						const uint16_t edge = shade(m0, light ? 0.35f : 0.75f, light ? 0 : 0.5f);
						for (int y = 0; y < l.h; y++)
							for (int x = 0; x < gw && gx0 + x < l.w; x++) {
								const uint16_t p = glyph[y * gw + x];
								if (!p) continue;
								const int r5 = (p >> 10) & 31, g5 = (p >> 5) & 31, b5 = p & 31;
								px[y * PW + gx0 + x] = r5 + g5 + b5 > 3 ? fill : edge; // contour noir de la police
							}
						free(glyph);
					}
				}
				// dilatation : tout pixel transparent voisin (8 directions) d'un pixel du texte devient noir opaque
				uint8_t *op = text->isSpeech() ? (uint8_t *)malloc((size_t)l.w * l.h) : nullptr;
				// en deux passes separables (voisins horizontaux, puis verticaux) : meme resultat que le test des 8
				// voisins, ~5 fois moins de travail (chaque replique nouvelle passait par ici : ~70 ms de rendu)
				uint8_t *hz = op ? (uint8_t *)malloc((size_t)l.w * l.h) : nullptr;
				if (op && hz) {
					const int W = l.w, H = l.h;
					for (int y = 0; y < H; y++)
						for (int x = 0; x < W; x++)
							op[y * W + x] = px[y * PW + x] != 0;
					for (int y = 0; y < H; y++) {
						const uint8_t *o = op + y * W;
						uint8_t *h = hz + y * W;
						for (int x = 0; x < W; x++)
							h[x] = o[x] | (x > 0 ? o[x - 1] : 0) | (x + 1 < W ? o[x + 1] : 0);
					}
					for (int y = 0; y < H; y++) {
						const uint8_t *h0 = y > 0 ? hz + (y - 1) * W : nullptr, *h1 = hz + y * W,
						              *h2 = y + 1 < H ? hz + (y + 1) * W : nullptr, *o = op + y * W;
						uint16_t *row = px + y * PW;
						for (int x = 0; x < W; x++)
							if (!o[x] && (h1[x] | (h0 ? h0[x] : 0) | (h2 ? h2[x] : 0))) row[x] = 0x8000;
					}
				}
				free(hz);
				free(op);
				l.tex = _hal->texCreateFromLinear(l.texW, l.texH, PvrTex::ARGB1555, px, PW, l.h);
				l.gen = _hal->texGen(l.tex);
				_hal->texSetNearest(l.tex); // texte a l'echelle 1 : chaque texel sur un pixel, sans flou
				_hal->texSetCategory(l.tex, PvrHal::kCatText);
				if (!l.tex && s_textLostLog < 12) {
					s_textLostLog++;
					fprintf(stderr, "PVR texte \"%.40s\" : pas de texture (%dx%d, VRAM libre %u Ko)\n", lines[j].c_str(), l.texW,
					        l.texH, (unsigned)(_hal->vramFree() / 1024));
				}
				static int ndiag = 0;
				if (ndiag < 0) { // diagnostic des textes (trop bavard pour la console serie de Flycast)
					ndiag++;
					int opaque = 0;
					for (int k = 0; k < PW * l.h; k++) opaque += px[k] != 0;
					fprintf(stderr, "PVR texte \"%.40s\" pos %d,%d taille %dx%d (tex %dx%d id %u) pixels %d couleur %02x%02x%02x\n",
					        lines[j].c_str(), l.x, l.y, l.w, l.h, l.texW, l.texH, (unsigned)l.tex, opaque,
					        fgColor.getRed(), fgColor.getGreen(), fgColor.getBlue());
				}
			}
			if (!px && s_textLostLog < 12) {
				s_textLostLog++;
				fprintf(stderr, "PVR texte \"%.40s\" : RAM refusee (%u Ko demandes, %u Ko libres dans le tas)\n", lines[j].c_str(),
				        (unsigned)((size_t)PW * l.h * 2 / 1024), (unsigned)(emiHeapFreeBytes() / 1024));
			}
			free(px);
			free(tw);
		}
		buf.free();
		l.xAdj = l.x - lineX0;
		l.pad = pad;
	}
}

void GfxPVR::drawTextObject(const TextObject *text) {
	emi_gfx_cnt[4]++;
	const PvrTextLine *ud = (const PvrTextLine *)text->getUserData();
	if (!ud || !_hal)
		return;
	int n = textHead(ud)->n;
	// Ligne sans texture valable : evincee de la VRAM, identifiant repris par une autre texture (la ligne aurait
	// dessine celle-ci : invisible ou fausse), ou creation refusee (VRAM pleine : nouvel essai toutes les 30 images).
	// Textures du texte refaites ; sinon la ligne restait invisible pour toujours (choix des menus actifs mais absents).
	bool redo = n != text->getNumLines();
	for (int i = 0; i < n && !redo; ++i) {
		const uint32_t g = ud[i].tex ? _hal->texGen(ud[i].tex) : 0;
		if (ud[i].tex && (g != ud[i].gen || !_hal->texResident(ud[i].tex))) {
			if (g != ud[i].gen) {
				g_emiTextCacheStat[2]++;
				if (s_textLostLog < 12) {
					s_textLostLog++;
					fprintf(stderr, "PVR texte \"%.40s\" : texture %u reprise par une autre (etat %d), ligne refaite\n",
					        ud[i].str.c_str(), (unsigned)ud[i].tex, _hal->texState(ud[i].tex));
				}
				const_cast<PvrTextLine &>(ud[i]).tex = 0; // plus a nous : ne pas la detruire
			}
			redo = true;
		} else if (!ud[i].tex && ud[i].texW > 0 && (int32_t)(_hal->frameCount() - textHead(ud)->retryFrame) >= 30) {
			redo = true;
		}
	}
	if (redo) {
		g_emiTextCacheStat[3]++;
		destroyTextObject(const_cast<TextObject *>(text));
		createTextObject(const_cast<TextObject *>(text));
		ud = (const PvrTextLine *)text->getUserData();
		if (!ud)
			return;
		textHead(ud)->retryFrame = _hal->frameCount();
		n = textHead(ud)->n;
	}
	for (int i = 0; i < n; ++i) {
		if (!ud[i].tex) continue;
		PvrQuad q;
		q.tex = ud[i].tex;
		q.x = (float)ud[i].x; q.y = (float)ud[i].y; q.w = (float)ud[i].w; q.h = (float)ud[i].h;
		q.u0 = 0.f; q.v0 = 0.f; q.u1 = (float)ud[i].w / ud[i].texW; q.v1 = (float)ud[i].h / ud[i].texH;
		q.useDepth = false; q.z = 0.f; q.argb = 0xffffffffu; q.blend = true;
		_hal->drawQuad(q);
	}
}

} // namespace Grim
#ifdef EMI_DC
// Ligne de sous-titre pour dc_mpeg.cpp : en-tete de polygone (texture du texte) et rectangle a l'ecran (640x480)
struct DcSubQuad { uint32_t hdr[8] __attribute__((aligned(32))); float x, y, w, h, u1, v1; };
#endif
namespace Grim {

int GfxPVR::subtitleQuads(const TextObject *text, void *out, int max) {
#ifdef EMI_DC
	const PvrTextLine *ud = (const PvrTextLine *)text->getUserData();
	if (!ud || !_hal) return 0;
	DcSubQuad *q = (DcSubQuad *)out;
	int k = 0;
	for (int i = 0; i < textHead(ud)->n && k < max; ++i) {
		if (!ud[i].tex || !_hal->texPolyHeader(ud[i].tex, q[k].hdr)) continue;
		q[k].x = (float)ud[i].x; q[k].y = (float)ud[i].y; q[k].w = (float)ud[i].w; q[k].h = (float)ud[i].h;
		q[k].u1 = (float)ud[i].w / ud[i].texW; q[k].v1 = (float)ud[i].h / ud[i].texH;
		k++;
	}
	return k;
#else
	(void)text; (void)out; (void)max;
	return 0;
#endif
}

// Sous-titre sans image : etat de chaque ligne (journal), pour savoir ce qui manque
void GfxPVR::subtitleDiag(const TextObject *text, char *buf, int n) {
	const PvrTextLine *ud = (const PvrTextLine *)text->getUserData();
	int k = snprintf(buf, n, "%d ligne(s)%s", text->getNumLines(), ud ? "" : ", pas de textures");
	for (int i = 0; ud && _hal && i < textHead(ud)->n && k > 0 && k < n; ++i)
		k += snprintf(buf + k, n - k, " ; ligne %d tex %u %dx%d (texte %dx%d) etat %d", i, (unsigned)ud[i].tex, ud[i].texW,
			ud[i].texH, ud[i].w, ud[i].h, _hal->texState(ud[i].tex));
}

void GfxPVR::destroyTextObject(TextObject *text) {
	const PvrTextLine *ud = (const PvrTextLine *)text->getUserData();
	if (!ud)
		return;
	if (_hal) {
		for (int i = 0; i < textHead(ud)->n; ++i) {
			if (!ud[i].tex) continue;
			if (_hal->texGen(ud[i].tex) != ud[i].gen) { g_emiTextCacheStat[2]++; continue; } // plus a nous
			const uint32_t bytes = (uint32_t)ud[i].texW * ud[i].texH * 2;
			if (!_hal->texResident(ud[i].tex) || bytes > kTextCacheBytes / 2) { _hal->texDestroy(ud[i].tex); continue; }
			while (s_textCacheBytes + bytes > kTextCacheBytes && textCachePurgeOne()) {}
			// texture gardee (cache) : place libre, sinon la plus ancienne est liberee
			int slot = -1;
			for (int k = 0; k < kTextCacheMax && slot < 0; k++) if (!s_textCache[k].tex) slot = k;
			if (slot < 0) {
				textCachePurgeOne();
				for (int k = 0; k < kTextCacheMax && slot < 0; k++) if (!s_textCache[k].tex) slot = k;
			}
			if (slot < 0) { _hal->texDestroy(ud[i].tex); continue; }
			PvrTextCacheEnt &e = s_textCache[slot];
			e.str = ud[i].str; e.font = ud[i].font; e.color = ud[i].color;
			e.speech = ud[i].speech; e.justify = ud[i].justify;
			e.xAdj = ud[i].xAdj; e.pad = ud[i].pad;
			e.w = ud[i].w; e.h = ud[i].h; e.texW = ud[i].texW; e.texH = ud[i].texH;
			e.tex = ud[i].tex; e.gen = ud[i].gen; e.stamp = ++s_textCacheStamp;
			s_textCacheBytes += bytes;
		}
	}
	textLinesDelete(const_cast<PvrTextLine *>(ud));
	text->setUserData(nullptr);
}

// Vignette des sauvegardes (EMI : 160x120, section SIMG ; sans elle, ThumbnailFromFile echoue en lisant la partie).
// Image precedente rejouee en texture (rendu en texture), lue en VRAM et reduite. Sous Flycast, la VRAM n'est pas
// toujours mise a jour par le rendu en texture : vignette alors noire, mais la sauvegarde reste valide. Sans capture
// possible : vignette unie.
// Moyenne par blocs de l'image affichee (capture par rendu en texture de la derniere image complete) : 40x30 couleurs.
// Sous Flycast, l'image rendue en texture n'est relue par le processeur que si l'option de copie des textures rendues
// vers la VRAM est active : sinon la vignette est noire.
uint16 *GfxPVR::bgThumbOf(const BitmapData *b) {
	for (uint i = 0; i < _bgThumbs.size(); i++)
		if (_bgThumbs[i].bmp == b)
			return _bgThumbs[i].pix;
	return nullptr;
}

// miniature d'un decor (40x30) agrandie en vignette (80x60), point par point
void GfxPVR::thumbFromBg(const uint16 *bg) {
	for (int y = 0; y < kCapH; y++)
		for (int x = 0; x < kCapW; x++)
			_thumb[y * kCapW + x] = bg[(y * kThumbH / kCapH) * kThumbW + x * kThumbW / kCapW];
}

// miniature de secours : decor dessine en dernier si on l'a, sinon dernier decor lu
bool GfxPVR::fallbackThumb(const char *why) {
	const uint16 *cur = _lastBg ? bgThumbOf(_lastBg) : nullptr;
	if (cur) {
		thumbFromBg(cur);
		fprintf(stderr, "PVR vignette : %s, miniature du decor affiche (%s)\n", why, _lastBg->_fname.c_str());
		return true;
	}
	if (!_bgValid) {
		fprintf(stderr, "PVR vignette : %s, aucune miniature de decor\n", why);
		return false;
	}
	thumbFromBg(_bgThumb);
	fprintf(stderr, "PVR vignette : %s, miniature du dernier decor lu\n", why);
	return true;
}

bool GfxPVR::captureThumb(bool older) {
	const uint16_t *cap = _hal ? _hal->captureScreen(older) : nullptr;
	if (!cap)
		return fallbackThumb("capture impossible");
	const int bw = _screenWidth / kCapW, bh = _screenHeight / kCapH;
	const int csh = _hal->captureShift(), cstride = 1024 >> csh; // capture a mi-resolution (patch caphalf)
	uint32 lum = 0;
	for (int ty = 0; ty < kCapH; ty++)
		for (int tx = 0; tx < kCapW; tx++) {
			uint32 r = 0, g = 0, b = 0, n = 0;
			for (int y = ty * bh; y < (ty + 1) * bh; y += 2)
				for (int x = tx * bw; x < (tx + 1) * bw; x += 2) {
					const uint16 p = cap[(y >> csh) * cstride + (x >> csh)];
					r += p >> 11;
					g += (p >> 5) & 63;
					b += p & 31;
					n++;
				}
			if (!n) n = 1;
			r /= n; g /= n; b /= n;
			_thumb[ty * kCapW + tx] = (uint16)((r << 11) | (g << 5) | b);
			lum += (r << 3) + (g << 2) + (b << 3);
		}
	const int avg = (int)(lum / (kCapW * kCapH));
	if (avg < 12 && (_bgValid || _lastBg)) {
		// capture illisible (noire) : miniature du decor courant a la place
		fprintf(stderr, "PVR vignette : capture noire (luminosite %d/765)\n", avg);
		return fallbackThumb("capture noire");
	}
	fprintf(stderr, "PVR vignette : luminosite moyenne %d/765\n", avg);
	return true;
}

// Pixels de la tuile 'index' qui tombent au centre des cases de la miniature 40x30, toutes couches (meme geometrie
// que drawBitmap). Les couches vont du premier plan (0) au fond (numLayers - 1) : une case garde la couche la plus
// proche qui y est opaque. Seule la couche 0 etait lue avant : c'est le premier plan (partiel) des decors a plusieurs
// couches, donc pas de miniature pour eux, et la vignette de secours etait celle d'un autre decor.
void GfxPVR::bgThumbTile(BitmapData *b, int index, const Graphics::Surface &tile) {
	if (!b->_texc || !b->_verts || !b->_layers || b->_numLayers < 1 || !tile.getPixels())
		return;
	if (index == 0) {
		memset(_bgWork, 0, sizeof(_bgWork));
		memset(_bgWorkL, 0xff, sizeof(_bgWorkL));
		_bgCover = 0;
	}
	const float *texc = b->_texc;
	for (int layer = 0; layer < b->_numLayers && layer < 255; layer++) {
	const uint32 off = b->_layers[layer]._offset;
	for (uint32 i = off; i < off + b->_layers[layer]._numImages && i < b->_numVerts; ++i) {
		const BitmapData::Vert &v = b->_verts[i];
		if ((int)v._texid != index)
			continue;
		uint32 ntex = v._pos * 4;
		for (uint32 n = v._verts / 4; n > 0; n--, ntex += 16) {
			if (ntex + 9 >= b->_numCoords * 4)
				break;
			const int dx1 = (int)(((texc[ntex + 0] + 1) * _screenWidth) / 2), dy1 = (int)(((1 - texc[ntex + 1]) * _screenHeight) / 2);
			const int dx2 = (int)(((texc[ntex + 8] + 1) * _screenWidth) / 2), dy2 = (int)(((1 - texc[ntex + 9]) * _screenHeight) / 2);
			const int srcX = (int)(texc[ntex + 2] * 256), srcY = (int)(texc[ntex + 3] * 256);
			for (int ty = 0; ty < kThumbH; ty++) {
				const int sy = ty * _screenHeight / kThumbH + _screenHeight / (2 * kThumbH);
				if (sy < dy1 || sy >= dy2)
					continue;
				const int py = srcY + sy - dy1;
				if (py < 0 || py >= tile.h)
					continue;
				for (int tx = 0; tx < kThumbW; tx++) {
					const int sx = tx * _screenWidth / kThumbW + _screenWidth / (2 * kThumbW);
					if (sx < dx1 || sx >= dx2)
						continue;
					const int px = srcX + sx - dx1;
					if (px < 0 || px >= tile.w)
						continue;
					const int k = ty * kThumbW + tx;
					if (_bgWorkL[k] <= layer)
						continue; // deja une couche plus proche
					uint32 r, g, bl;
					if (tile.format.bytesPerPixel == 2) {
						const uint16 p = *(const uint16 *)tile.getBasePtr(px, py); // ABGR1555 (format des .til 16 bits)
						if (layer + 1 < b->_numLayers && !(p & 0x8000))
							continue; // transparent (sauf au fond)
						r = (p & 31) << 3; g = ((p >> 5) & 31) << 3; bl = ((p >> 10) & 31) << 3;
					} else {
						const byte *q = (const byte *)tile.getBasePtr(px, py); // octets R, G, B, A
						if (layer + 1 < b->_numLayers && q[3] < 128)
							continue;
						r = q[0]; g = q[1]; bl = q[2];
					}
					if (!_bgWork[k])
						_bgCover++;
					_bgWorkL[k] = (uint8)layer;
					_bgWork[k] = (uint16)(((r >> 3) << 11) | ((g >> 2) << 5) | (bl >> 3)) | 0x20; // jamais 0
				}
			}
		}
	}
	}
	if (index == b->_numImages - 1 && _bgCover > kThumbW * kThumbH * 3 / 5) {
		memcpy(_bgThumb, _bgWork, sizeof(_bgThumb));
		_bgValid = true;
		uint16 *t = bgThumbOf(b);
		if (!t) {
			BgThumb e = { b, new uint16[kThumbW * kThumbH] };
			_bgThumbs.push_back(e);
			t = e.pix;
		}
		memcpy(t, _bgWork, sizeof(_bgWork));
	}
}

Bitmap * GfxPVR::getScreenshot(int w, int h, bool useStored) {
	// useStored : image memorisee a l'ouverture du menu (sinon on capturerait le menu lui-meme)
	if (!(useStored && _thumbValid))
		_thumbValid = captureThumb();
	const bool had = _thumbValid;
	_thumbValid = false; // une image memorisee ne sert qu'une fois (sinon la sauvegarde suivante la reprenait)
	const Graphics::PixelFormat f565(2, 5, 6, 5, 0, 11, 5, 0, 0);
	Graphics::Surface big;
	big.create(w, h, f565);
	if (had) {
		for (int y = 0; y < h; y++) {
			uint16 *row = (uint16 *)big.getBasePtr(0, y);
			const int ty = y * kCapH / h;
			for (int x = 0; x < w; x++)
				row[x] = _thumb[ty * kCapW + x * kCapW / w];
		}
	} else {
		big.fillRect(Common::Rect(0, 0, w, h), f565.RGBToColor(24, 40, 72));
	}
	Bitmap *bmp = new Bitmap(big, w, h, "screenshot");
	big.free();
	return bmp;
}

void GfxPVR::storeDisplay() {
	// appele a l'ouverture du menu (ScreenshotForSavegame), pendant une image : la capture est remise a la fin de
	// cette image (flipBuffer) ; en attendant, miniature de secours
	_thumbValid = fallbackThumb("capture remise a la fin de l'image");
	_thumbDeferred = true;
}

void GfxPVR::copyStoredToDisplay() {
	// TODO(PVR)
}

void GfxPVR::dimScreen() {
	// TODO(PVR)
}

void GfxPVR::dimRegion(int x, int y, int w, int h, float level) {
	// TODO(PVR)
	(void)x;
	(void)y;
	(void)w;
	(void)h;
	(void)level;
}

void GfxPVR::irisAroundRegion(int x1, int y1, int x2, int y2) {
	// TODO(PVR)
	(void)x1;
	(void)y1;
	(void)x2;
	(void)y2;
}

void GfxPVR::drawEmergString(int x, int y, const char *text, const Color &fgColor) {
	// TODO(PVR)
	(void)x;
	(void)y;
	(void)text;
	(void)fgColor;
}

void GfxPVR::loadEmergFont() {
	// TODO(PVR)
}

// Aplat 2D (sans texture), dans l'ordre des appels.
void GfxPVR::fillRect2D(float x, float y, float w, float h, uint32_t argb, bool blend) {
	if (!_hal || w <= 0.f || h <= 0.f)
		return;
	PvrQuad q;
	q.tex = 0; q.x = x; q.y = y; q.w = w; q.h = h;
	q.u0 = q.v0 = 0.f; q.u1 = q.v1 = 1.f;
	q.useDepth = false; q.z = 0.f; q.argb = argb; q.blend = blend;
	_hal->drawQuad(q);
}

void GfxPVR::drawDimPlane() {
	// EMI : voile noir d'opacite _dimLevel sur tout l'ecran (menus, pause).
	if (_dimLevel <= 0.0f)
		return;
	const float a = _dimLevel > 1.f ? 1.f : _dimLevel;
	fillRect2D(0.f, 0.f, (float)_screenWidth, (float)_screenHeight, (uint32_t)(a * 255.f) << 24, true);
}

void GfxPVR::drawRectangle(const PrimitiveObject *primitive) {
	const float x1 = primitive->getP1().x * _scaleW, y1 = primitive->getP1().y * _scaleH;
	const float x2 = primitive->getP2().x * _scaleW, y2 = primitive->getP2().y * _scaleH;
	{
		static int nLog = 0;
		if (nLog < 6 && g_grim->getGameType() == GType_MONKEY4) {
			nLog++;
			const Color cc(primitive->getColor());
			fprintf(stderr, "PVR rectangle (primitive) : (%d,%d)-(%d,%d) couleur %02x%02x%02x %s\n", (int)x1, (int)y1, (int)x2,
				(int)y2, cc.getRed(), cc.getGreen(), cc.getBlue(), primitive->isFilled() ? "plein" : "contour");
		}
	}
	const Color c(primitive->getColor());
	const uint32_t argb = 0xff000000u | (c.getRed() << 16) | (c.getGreen() << 8) | c.getBlue();
	if (primitive->isFilled()) {
		fillRect2D(x1, y1, x2 + 1 - x1, y2 + 1 - y1, argb, false);
	} else {
		fillRect2D(x1, y1, x2 + 1 - x1, 1.f, argb, false);
		fillRect2D(x1, y2, x2 + 1 - x1, 1.f, argb, false);
		fillRect2D(x1, y1, 1.f, y2 + 1 - y1, argb, false);
		fillRect2D(x2, y1, 1.f, y2 + 1 - y1, argb, false);
	}
}

void GfxPVR::drawLine(const PrimitiveObject *primitive) {
	// Comme GfxOpenGL::drawLine : trait opaque de _scaleW pixels d'epaisseur, coordonnees du jeu a l'echelle de l'ecran.
	// EMI : la carte marine (tri.lua, DrawLine / ChangePrimitive) trace ainsi le pointille rose derriere le bateau
	// (journal du 30/11 : segments obliques de 2-3 px, couleur ff95ff). Les lignes etaient ignorees pour EMI depuis
	// une fausse piste (traits fins a travers l'image, en fait les tuiles du decor : NOTES, "Traits fins").
	if (!_hal)
		return;
	const float x1 = primitive->getP1().x * _scaleW, y1 = primitive->getP1().y * _scaleH;
	const float x2 = primitive->getP2().x * _scaleW, y2 = primitive->getP2().y * _scaleH;
	const Color c(primitive->getColor());
	const uint32_t argb = 0xff000000u | (c.getRed() << 16) | (c.getGreen() << 8) | c.getBlue();
	const float dx = x2 - x1, dy = y2 - y1;
	const float wid = _scaleW > 1.f ? _scaleW : 1.f;
	if (dx > -0.5f && dx < 0.5f) { // vertical (ou point) : rectangle net
		fillRect2D(x1 - 0.5f * (wid - 1.f), y1 < y2 ? y1 : y2, wid, (dy < 0 ? -dy : dy) + 1.f, argb, false);
		return;
	}
	if (dy > -0.5f && dy < 0.5f) { // horizontal
		fillRect2D(x1 < x2 ? x1 : x2, y1 - 0.5f * (wid - 1.f), (dx < 0 ? -dx : dx) + 1.f, wid, argb, false);
		return;
	}
	// oblique : bande de deux triangles le long du segment (centre des pixels : +0.5)
	const float len = sqrtf(dx * dx + dy * dy);
	const float nx = -dy / len * 0.5f * wid, ny = dx / len * 0.5f * wid;
	PvrMath::ScreenVert v[4];
	const float px[4] = { x1 + nx, x1 - nx, x2 + nx, x2 - nx }, py[4] = { y1 + ny, y1 - ny, y2 + ny, y2 - ny };
	for (int i = 0; i < 4; i++) {
		v[i].x = px[i] + 0.5f; v[i].y = py[i] + 0.5f; v[i].z = 1.f;
		v[i].u = v[i].v = 0.f; v[i].argb = argb;
	}
	_hal->drawTriMode(0, v, 0, false);
	_hal->drawTriMode(0, v + 1, 0, false);
}

void GfxPVR::drawPolygon(const PrimitiveObject *primitive) {
	// TODO(PVR)
	(void)primitive;
}

const Graphics::PixelFormat GfxPVR::getMovieFormat() const {
	// TODO(PVR)
	return Graphics::PixelFormat(2, 5, 6, 5, 0, 11, 5, 0, 0);
}

// Echange avec engines/grim/movie/movie.cpp (patch movieahead) : nombre d'images gardees par l'anneau,
// image en cours de decodage (ou l'ecrire) et image a afficher.

bool GfxPVR::ringSlotFree(int fr) const {
	// tampon de l'image fr libre : il n'a jamais servi, ou son image precede celle a l'ecran (l'image affichee, ou la
	// plus recente qui ne la depasse pas, est alors une autre image de l'anneau : les images y sont consecutives)
	if (!_ringN) return false;
	const int slot = (fr < 0 ? 0 : fr) % _ringN;
	return _ringFrame[slot] < 0 || _ringFrame[slot] < g_emiMovieShowFrame;
}

// Tampon RAM libre pour une image de 'bytes' octets : deja alloue, ou alloue s'il reste au moins 1 Mo de memoire
// libre apres lui (trous du tas + place au-dessus du tas, jusqu'a la fin des 16 Mo). -1 sinon. 12 tampons au plus
// (5,4 Mo en 640x480). Avant video-mem : 8 tampons et 1,5 Mo de marge (lancee depuis le menu, intro_a n'avait que
// 2 tampons avec 1,7 Mo libres).
int GfxPVR::ramGet(size_t bytes) {
	if (_ramSize && _ramSize != bytes) return -1;
	for (int i = 0; i < _ramN; i++)
		if (!_ramUsed[i]) { _ramUsed[i] = true; return i; }
	if (_ramN >= kRam || _ramRefused) return -1;
#ifdef EMI_DC
	{
		const size_t freeB = emiHeapFreeBytes(); // compteur du tas (mallinfo : tout le tas parcouru)
		if (freeB < bytes + (1u << 20)) {
			_ramRefused = true;
			fprintf(stderr, "VIDEO : pas de tampon RAM de plus (%u Ko libres), %d image(s) en RAM\n", (unsigned)(freeB / 1024), _ramN);
			return -1;
		}
	}
#endif
	void *raw = malloc(bytes + 32);
	if (!raw) { _ramRefused = true; return -1; }
	_ramRaw[_ramN] = raw;
	uint8_t *b = (uint8_t *)(((uintptr_t)raw + 31) & ~(uintptr_t)31); // 32 octets : copies rapides (SH4ZAM)
	_ramBuf[_ramN] = b;
	_ramUsed[_ramN] = true;
	_ramSize = bytes;
	fprintf(stderr, "VIDEO : tampon RAM %d alloue (%u Ko)\n", _ramN + 1, (unsigned)(bytes / 1024));
	return _ramN++;
}

// Recopie une image en attente dans les plans du decodeur vers un tampon RAM (libere ces plans pour le decodage)
bool GfxPVR::pendToRam(PendYuv &p) {
	if (p.ram >= 0) return true;
	const int yW = p.w, cW = p.w / 2, cH = p.h / 2;
	const size_t yB = (size_t)yW * p.h, cB = (size_t)cW * cH;
	const int r = ramGet(yB + 2 * cB);
	if (r < 0) return false;
	uint8_t *d = _ramBuf[r];
#ifdef EMI_DC
	// SH4ZAM : shz_memcpy8 (entierement en ligne : registres flottants doubles, 64 octets par tour, prechargement),
	// source et destination alignees sur 8 octets, taille multiple de 8. Les autres copies de SH4ZAM (shz_memcpy,
	// shz_memcpy32...) appellent shz_memcpy128_sh4_, en assembleur, absent de third_party/sh4zam (en-tetes seuls).
	// Plans Bink sans marge (pas = largeur) : un seul appel par plan.
	const uintptr_t al = (uintptr_t)p.y | (uintptr_t)p.u | (uintptr_t)p.v | (uintptr_t)d | yB | cB;
	if (p.yPitch == yW && p.uvPitch == cW && !(al & 7)) {
		shz_memcpy8(d, p.y, yB);
		shz_memcpy8(d + yB, p.u, cB);
		shz_memcpy8(d + yB + cB, p.v, cB);
	} else
#endif
	{
		for (int i = 0; i < p.h; i++) memcpy(d + (size_t)i * yW, p.y + (size_t)i * p.yPitch, yW);
		for (int i = 0; i < cH; i++) {
			memcpy(d + yB + (size_t)i * cW, p.u + (size_t)i * p.uvPitch, cW);
			memcpy(d + yB + cB + (size_t)i * cW, p.v + (size_t)i * p.uvPitch, cW);
		}
	}
	p.y = d; p.u = d + yB; p.v = d + yB + cB;
	p.yPitch = yW; p.uvPitch = cW;
	p.ram = r;
	return true;
}

// Dans l'ordre de la file : les images encore dans les plans du decodeur passent en RAM tant qu'il y a un tampon
// (les images en RAM restent ainsi les plus anciennes, celles du decodeur les plus recentes).
void GfxPVR::pendMigrate() {
	for (int i = 0; i < _nPend; i++)
		if (_pend[i].ram < 0 && !pendToRam(_pend[i]))
			break;
}

void GfxPVR::ramFreeAll() {
	for (int i = 0; i < _ramN; i++) { free(_ramRaw[i]); _ramRaw[i] = nullptr; _ramBuf[i] = nullptr; _ramUsed[i] = false; }
	_ramN = 0;
	_ramSize = 0;
	_ramRefused = false;
}

bool GfxPVR::flushPendingYuv() {
	while (_nPend > 0 && ringSlotFree(_pend[0].fr)) {
		const PendYuv p = _pend[0];
		for (int i = 1; i < _nPend; i++) _pend[i - 1] = _pend[i];
		_nPend--;
		const bool ok = writeRing(p.y, p.u, p.v, p.w, p.h, p.yPitch, p.uvPitch, p.fr);
		if (p.ram >= 0) _ramUsed[p.ram] = false;
		if (!ok) {
			_nPend = 0; // envoi refuse (ne devrait pas arriver) : on abandonne la file, l'anneau garde ses images
			for (int i = 0; i < _ramN; i++) _ramUsed[i] = false;
			return true;
		}
	}
	pendMigrate(); // tampons RAM liberes : les images encore dans le decodeur y passent
	return _nPend == 0;
}

bool GfxPVR::releaseIdleRing() {
	if (!_ringN || _movieDrawnAt == _frameNo)
		return false;
	fprintf(stderr, "PVR video : anneau de %d textures rendu pour une allocation du jeu\n", _ringN);
	destroyRing();
	return true;
}

void GfxPVR::destroyRing() {
	_nPend = 0;
	ramFreeAll();
	// VRAM rendue puis reprise aussitot par d'autres textures : pas pendant que le PVR lit encore ces tampons
	for (int i = 0; i < kRing; i++)
		if (_hal && _ringTex[i] && _ringDrawnAt[i] >= 0 && _ringDrawnAt[i] + 1 >= (int64_t)_frameNo) {
			_hal->waitRenderDone();
			break;
		}
	for (int i = 0; i < kRing; i++) {
		if (_hal && _ringTex[i]) _hal->texDestroy(_ringTex[i]);
		_ringTex[i] = 0; _ringFrame[i] = -1; _ringDrawnAt[i] = -1;
	}
	_ringN = 0; _ringWrittenFor = -1;
	_movieYuv = _movieYuvFresh = false;
	g_emiMovieRing = 1;
}

void GfxPVR::prepareMovieFrame(Graphics::Surface *frame) {
	// Videos (Bink) : images deja envoyees au convertisseur YUV materiel (anneau) : rien a faire.
	if (_ringN && _ringWrittenFor == g_emiMovieWriteFrame) {
		_movieYuvFresh = false;
		return;
	}
	// Sinon (videos avec alpha...) : image RGB565 (getMovieFormat) recopiee dans une texture lineaire.
	if (!_hal || !frame || frame->w <= 0 || frame->h <= 0 || !frame->getPixels()) // pixels absents : image envoyee au PVR (binkmem)
		return;
	if (_ringN) destroyRing();
	Graphics::Surface *conv = nullptr;
	const Graphics::Surface *f = frame;
	if (frame->format != getMovieFormat()) {
		conv = frame->convertTo(getMovieFormat());
		if (!conv) return;
		f = conv;
	}
	int tw = 8, th = 8;
	while (tw < f->w && tw < 1024) tw <<= 1;
	while (th < f->h && th < 1024) th <<= 1;
	if (_movieTex && (tw != _movieTW || th != _movieTH)) { _hal->texDestroy(_movieTex); _movieTex = 0; }
	if (!_movieTex) { _movieTex = _hal->texCreateLinear(tw, th); _movieTW = tw; _movieTH = th; }
	_movieW = f->w < tw ? f->w : tw;
	_movieH = f->h < th ? f->h : th;
	if (_movieTex)
		_hal->texUploadLinear(_movieTex, (const uint16_t *)f->getPixels(), _movieW, _movieH, f->pitch);
	if (conv) { conv->free(); delete conv; }
}

bool GfxPVR::uploadYuvFrame(const uint8_t *y, const uint8_t *u, const uint8_t *v, int w, int h, int yPitch, int uvPitch) {
	if (!_hal || (w & 15) || (h & 15))
		return false;
	int tw = 16, th = 16;
	while (tw < w) tw <<= 1;
	while (th < h) th <<= 1;
	// Cinematiques (movie.cpp en demande 5) : autant de textures que la VRAM en laisse, jusqu'a kRing (8). Chaque
	// image d'avance de plus absorbe une partie des changements de plan (images 3 a 4 fois plus longues a decoder).
	int want = g_emiMovieRingWant < 1 ? 1 : (g_emiMovieRingWant >= 5 ? (int)kRing : g_emiMovieRingWant);
	if (_ringN && (tw != _movieTW || th != _movieTH || (_ringN != want && g_emiMovieWriteFrame <= 0))) destroyRing();
	if (!_ringN) {
		if (_movieTex) { _hal->texDestroy(_movieTex); _movieTex = 0; } // texture RGB d'une video precedente
		for (int i = 0; i < want; i++) {
			// au-dela de 3 images : seulement s'il reste 640 Ko de VRAM (~5,9 Mo pour les textures) pour le reste de
			// la scene (sous-titres, decor d'une video jouee en jeu). 1 Mo avant video-mem : anneau de 4 a l'intro
			// avec encore 1,8 Mo libres.
			const size_t one = (size_t)w * h * 2; // texture stride : h lignes seulement (texCreateYuv)
			if (i >= 3 && _hal->vramUsed() + one + (640u << 10) > 5900u * 1024u)
				break;
			_ringTex[i] = _hal->texCreateYuv(w, h);
			if (!_ringTex[i]) break;
			_ringN++;
		}
		if (!_ringN) return false;
		_movieTW = tw; _movieTH = th;
		g_emiMovieRing = _ringN;
		fprintf(stderr, "PVR video : anneau de %d textures YUV (%d image(s) d'avance)\n", _ringN, _ringN - 1);
	}
	const int fr = g_emiMovieWriteFrame;
	if (fr <= 0) { for (int i = 0; i < kRing; i++) _ringFrame[i] = -1; _nPend = 0; for (int i = 0; i < _ramN; i++) _ramUsed[i] = false; } // nouvelle video
	// Decodage d'avance : tampon encore utile (image a l'ecran ou a venir), ou images plus anciennes deja en attente
	// -> l'image attend, en RAM si un tampon est libre, sinon dans les plans du decodeur (movie.cpp ne decode plus
	// tant que 2 images attendent dans le decodeur).
	if (g_emiMoviePendOk && _ringN > 1 && (_nPend > 0 || !ringSlotFree(fr))) {
		pendMigrate();
		if (_nPend >= kPend || pendingYuv() >= 2)
			return false; // ne devrait pas arriver : movie.cpp attend avant de decoder
		PendYuv &p = _pend[_nPend++];
		p.y = y; p.u = u; p.v = v; p.w = w; p.h = h; p.yPitch = yPitch; p.uvPitch = uvPitch; p.fr = fr; p.ram = -1;
		pendToRam(p); // sinon reste dans le decodeur
		_ringWrittenFor = fr; // image prise en charge : pas de conversion RGB (prepareMovieFrame)
		_movieW = w; _movieH = h;
		_movieYuv = true;
		return true;
	}
	return writeRing(y, u, v, w, h, yPitch, uvPitch, fr);
}

bool GfxPVR::writeRing(const uint8_t *y, const uint8_t *u, const uint8_t *v, int w, int h, int yPitch, int uvPitch, int fr) {
	const int slot = (fr < 0 ? 0 : fr) % _ringN;
	// Sur la console, le PVR dessine la scene precedente pendant que l'image suivante se prepare : si elle affichait
	// ce tampon, le convertisseur YUV le reecrirait pendant sa lecture (Flycast rend instantanement, sans ce
	// probleme). On attend la fin de ce rendu (quelques ms, et seulement dans ce cas).
	if (_ringDrawnAt[slot] >= 0 && _ringDrawnAt[slot] + 1 == (int64_t)_frameNo)
		_hal->waitRenderDone();
	if (!_hal->texUploadYuv420(_ringTex[slot], y, u, v, w, h, yPitch, uvPitch))
		return false;
	_ringFrame[slot] = fr;
	_ringWrittenFor = fr;
	_movieW = w; _movieH = h;
	_movieYuv = _movieYuvFresh = true;
	return true;
}

void GfxPVR::drawMovieFrame(int offsetX, int offsetY) {
	emi_gfx_cnt[6]++;
	if (!_hal)
		return;
	uint32_t tex = _movieTex;
	if (_ringN) { // image demandee, sinon la plus recente qui ne la depasse pas
		int best = -1;
		for (int i = 0; i < _ringN; i++) {
			if (_ringFrame[i] < 0 || _ringFrame[i] > g_emiMovieShowFrame) continue;
			if (best < 0 || _ringFrame[i] > _ringFrame[best]) best = i;
		}
		if (best < 0) { // aucune image prete pour ce moment : la plus recente deja ecrite (jamais un tampon vide)
			for (int i = 0; i < _ringN; i++)
				if (_ringFrame[i] >= 0 && (best < 0 || _ringFrame[i] > _ringFrame[best])) best = i;
		}
		if (best < 0) { // rien d'ecrit encore (debut de video) : rien plutot que la VRAM non initialisee (vert)
			_movieDrawnAt = _frameNo;
			return;
		}
		tex = _ringTex[best];
		_ringDrawnAt[best] = _frameNo;
	}
	if (!tex)
		return;
	_movieDrawnAt = _frameNo;
	PvrQuad q;
	q.tex = tex;
	q.x = (float)offsetX; q.y = (float)offsetY;
	q.w = (float)_movieW; q.h = (float)_movieH;
	q.u0 = 0.f; q.v0 = 0.f;
	q.u1 = (float)_movieW / _movieTW; q.v1 = (float)_movieH / _movieTH;
	q.useDepth = false; q.z = 0.f;
	q.argb = 0xffffffffu; q.blend = false;
	_hal->drawQuad(q);
}

void GfxPVR::releaseMovieFrame() {
	if (_hal && _movieTex)
		_hal->texDestroy(_movieTex);
	_movieTex = 0;
	destroyRing();
}

const char * GfxPVR::getVideoDeviceName() {
	// TODO(PVR)
	return "PowerVR2 (Dreamcast)";
}

// Vignette d'une partie (ThumbnailFromFile, lua_v2.cpp, patch thumb565) : lignes 5-6-5 fournies par l'appelant,
// ecrites en ARGB1555 opaque (comme la conversion 32 bits puis createTexture) directement en VRAM. Journaux du 01/12 :
// l'image de 256x128 en RAM (64 Ko d'un seul tenant) etait refusee, vignettes par defaut dans le menu Charger.
struct DcRows1555 { void (*row)(void *, int, uint16 *); void *ctx; int w; };
static void dcRows1555(void *ctx, int y, uint16_t *out) {
	const DcRows1555 &r = *(const DcRows1555 *)ctx;
	r.row(r.ctx, y, (uint16 *)out);
	for (int x = 0; x < r.w; x++) {
		const uint16_t c = out[x];
		out[x] = (uint16_t)(0x8000 | ((c >> 11) << 10) | (((c >> 6) & 31) << 5) | (c & 31));
	}
}

bool GfxPVR::createSpecialtyTextureRows(uint id, int width, int height, void (*row)(void *ctx, int y, uint16 *out), void *ctx) {
	if (!_hal || id >= _numSpecialtyTextures || !PvrTex::isPow2(width) || !PvrTex::isPow2(height) || width < 8 ||
			height < 8 || width > 1024 || height > 1024)
		return false;
	Texture &t = _specialtyTextures[id];
	if (t._texture)
		destroyTexture(&t);
	delete[] t._data;
	t._data = nullptr;
	t._width = width;
	t._height = height;
	t._bpp = 4;
	t._hasAlpha = true;
	DcRows1555 rc = { row, ctx, width };
	uint32_t *ids = new uint32_t[1];
	ids[0] = _hal->texCreateFromRows(width, height, PvrTex::ARGB1555, dcRows1555, &rc);
	if (ids[0]) {
		_hal->texSetCategory(ids[0], PvrHal::kCatModel);
		_hal->texSetClamp(ids[0]);
	} else {
		fprintf(stderr, "PVR vignette %dx%d : texture refusee (VRAM)\n", width, height);
	}
	t._texture = ids;
	return true;
}

bool GfxPVR::specialtyFromScreenView(uint id, int x, int y, int width, int height) {
	// Rendu en texture de l'image precedente par le PVR (marche aussi sous Flycast) : la specialty est une vue.
	const uint32_t view = (_hal && id < _numSpecialtyTextures) ? _hal->texCreateScreenView(x, y, width, height) : 0;
	if (!view)
		return false;
	Texture &t = _specialtyTextures[id];
	if (t._texture)
		destroyTexture(&t);
	t._width = width;
	t._height = height;
	t._bpp = 4;
	t._hasAlpha = false;
	uint32_t *ids = new uint32_t[1];
	ids[0] = view;
	t._texture = ids;
	return true;
}

void GfxPVR::createSpecialtyTextureFromScreen(uint id, uint8 *data, int x, int y, int width, int height) {
	// Transitions EMI : copie de l'image affichee, puis texture "specialtyN".
	// 1) vue sur l'image precedente (specialtyFromScreenView)
	if (specialtyFromScreenView(id, x, y, width, height))
		return;
	if (!data)
		return; // tampon refuse (tas morcele) : specialty laissee telle quelle plutot que plantage
	// 2) Repli : lecture du framebuffer en VRAM (materiel reel), sinon noir.
	if (!_hal || !_hal->readScreen(x, y, width, height, data))
		for (int i = 0; i < width * height; i++) { data[i * 4] = data[i * 4 + 1] = data[i * 4 + 2] = 0; data[i * 4 + 3] = 255; }
	createSpecialtyTexture(id, data, width, height);
}

void GfxPVR::makeScreenTextures() {
	// GfxBase::makeScreenTextures prenait toujours 256 Ko (new, 256x256x4) avant les 8 copies, alors que les vues du
	// PVR n'en ont pas besoin : tas morcele a l'atoll de Jambalaya (1368 Ko libres, aucun bloc de 256 Ko) -> new
	// refuse -> plantage "memoire epuisee" (log 003 du 06/12). Tampon pris seulement si une vue est refusee, par
	// malloc (pas de plantage s'il est refuse a son tour).
	static const int r[8][4] = {
		{0, 0, 256, 256}, {256, 0, 256, 256}, {512, 0, 128, 128}, {512, 128, 128, 128},
		{0, 256, 256, 256}, {256, 256, 256, 256}, {512, 256, 128, 128}, {512, 384, 128, 128}
	};
	uint8 *buffer = nullptr;
	bool tried = false;
	for (uint i = 0; i < 8; i++) {
		if (specialtyFromScreenView(i, r[i][0], r[i][1], r[i][2], r[i][3]))
			continue;
		if (!tried) {
			tried = true;
			buffer = (uint8 *)malloc(256 * 256 * 4);
			if (!buffer)
				fprintf(stderr, "PVR captures de l'ecran : vue refusee et tampon de 256 Ko refuse, captures gardees\n");
		}
		createSpecialtyTextureFromScreen(i, buffer, r[i][0], r[i][1], r[i][2], r[i][3]);
	}
	free(buffer);
}

void GfxPVR::setBlendMode(bool additive) {
	// Appele par EMIModel::setTex avant chaque face (drapeau BlendAdditive du materiau) : GL fait
	// glBlendFunc(SRC_ALPHA, ONE). Applique dans drawEMIModelFace seulement (seul appelant).
	_blendAdditive = additive;
}

void GfxPVR::setupLight(Light *light, int lightId) {
	// EMI calcule l'eclairage des sommets sur le CPU (EMIModel::updateLighting) : on ne garde que l'etat,
	// utile aux anciens modeles Grim (drawModelFace) si on les porte un jour.
	if (lightId < 0 || lightId >= kMaxLights)
		return;
	_lightsOn = true;
	PvrLightState &s = _lights[lightId];
	s.on = true;
	s.type = (int)light->_type;
	const float intensity = light->_scaledintensity;
	s.color[0] = light->_color.getRed() * intensity;
	s.color[1] = light->_color.getGreen() * intensity;
	s.color[2] = light->_color.getBlue() * intensity;
	s.pos[0] = light->_pos.x(); s.pos[1] = light->_pos.y(); s.pos[2] = light->_pos.z();
	s.dir[0] = light->_dir.x(); s.dir[1] = light->_dir.y(); s.dir[2] = light->_dir.z();
	s.penumbra = light->_penumbraangle;
}

void GfxPVR::turnOffLight(int lightId) {
	if (lightId >= 0 && lightId < kMaxLights)
		_lights[lightId].on = false;
}

#ifdef EMI_DC
// Dreamcast : rendu PVR reel (KallistiOS)
extern "C" void dc_console_suspend();
GfxBase *emiCreatePvrRenderer() {
	dc_console_suspend(); // le PVR reprend l'affichage
	PvrHalKos *hal = new PvrHalKos();
	if (!hal->init()) { delete hal; return nullptr; }
	fputs("PVR GfxPVR cree\n", stderr);
	return new GfxPVR(hal);
}
#elif defined(EMI_GFX_PVR)
// Mesure sur PC : cree le rendu PVR si EMI_GFX=pvr (appele depuis grim.cpp, qui n'a pas le droit d'utiliser getenv).
GfxBase *emiCreatePvrRenderer() {
	const char *e = getenv("EMI_GFX");
	if (!e || strcmp(e, "pvr"))
		return nullptr;
	PvrHalNull *hal = new PvrHalNull();
	if (getenv("EMI_VRAM_KB"))
		hal->vramLimit = (size_t)atol(getenv("EMI_VRAM_KB")) * 1024;
	return new GfxPVR(hal);
}
#endif

#ifdef EMI_DC
namespace {
GfxPVR *emiPendTarget() { return s_yuvTarget; }
}
#endif

} // namespace Grim

#ifdef EMI_DC
// Patch moviepend (engines/grim/movie/movie.cpp)
int g_emiMoviePending() { Grim::GfxPVR *g = Grim::emiPendTarget(); return g ? g->pendingYuv() : 0; }
int g_emiMovieQueued() { Grim::GfxPVR *g = Grim::emiPendTarget(); return g ? g->pendingYuvAll() : 0; }
int g_emiMovieRamFrames() { Grim::GfxPVR *g = Grim::emiPendTarget(); return g ? g->ramFrames() : 0; }
int g_emiMovieRamMax() { return Grim::GfxPVR::ramMax(); }
bool g_emiMovieFlushPending() { Grim::GfxPVR *g = Grim::emiPendTarget(); return g ? g->flushPendingYuv() : true; }
void g_emiMovieDropPending() { Grim::GfxPVR *g = Grim::emiPendTarget(); if (g) g->dropPendingYuv(); }
#endif

#ifdef EMI_DC
// Sous-titres des cinematiques MPEG (dc/emi/dc_mpeg.cpp, qui n'inclut pas ScummVM).
// dcSubLoad : liste des sous-titres de l'en-tete SMUSH du Bink (<video>.m4b, comme BinkPlayer::loadFile) et
// cadence du Bink (les numeros d'images des sous-titres sont ceux du Bink). Rend le nombre de sous-titres.
struct DcSubEntry { int start, end; char id[48]; };
int dcSubLoad(const char *name, DcSubEntry *out, int max, double *fps) {
	*fps = 0;
	Common::String n(name);
	if (!n.hasSuffixIgnoreCase(".m4b")) n += ".m4b";
	Common::SeekableReadStream *st = SearchMan.createReadStreamForMember(Common::Path(n));
	if (!st) return -1;
	char h[6] = {0};
	uint32 binkPos = 0;
	int count = 0;
	if (st->read(h, 5) == 5 && !strcmp(h, "SMUSH")) {
		static unsigned char buf[0x2000];
		const uint32 got = st->read(buf, sizeof buf - 1);
		for (uint32 i = 0; i < got; i++) buf[i] ^= 0xd2;
		buf[got] = 0;
		binkPos = (uint32)strtoul((const char *)buf, nullptr, 10); // longueur de l'en-tete = debut du Bink
		const char *p = strstr((const char *)buf, "BEGINDATA");
		const char *e = p ? strstr(p, "ENDOFDATA") : nullptr;
		if (p && e && binkPos > 5 && binkPos - 5 <= got) {
			p = strchr(p, '\n');
			while (p && p < e && count < max) {
				while (p < e && (*p == '\n' || *p == '\r')) p++;
				if (p >= e) break;
				DcSubEntry &s = out[count];
				char id[48];
				if (sscanf(p, "%d %d %47s", &s.start, &s.end, id) == 3) {
					memcpy(s.id, id, sizeof s.id);
					count++;
				}
				p = strchr(p, '\n');
			}
		}
	}
	// en-tete Bink : cadence = numerateur / denominateur (octets 28 et 32)
	uint8 bh[36];
	if (st->seek(binkPos) && st->read(bh, 36) == 36 && bh[0] == 'B' && bh[1] == 'I' && bh[2] == 'K') {
		const uint32 num = READ_LE_UINT32(bh + 28), den = READ_LE_UINT32(bh + 32);
		if (num && den) *fps = (double)num / den;
	}
	delete st;
	return count;
}

// texte d'un sous-titre, cree comme BinkPlayer::handleFrame (police et couleur des repliques) et rendu tout de
// suite en textures (createTextObject) ; nullptr si rien a afficher
// Poignee d'un sous-titre : pointeur faible du pool (remis a nul si le jeu detruit le texte lui-meme). Video en
// fond (le jeu tourne) : TextObject::update detruisait un texte "parole" a la fin de sa duree pendant que la
// video le gardait -> double delete, console figee (son de la video en boucle, journal 019 suivant).
namespace { struct DcSub { Grim::TextObject::Ptr t; }; }
void *dcSubCreate(const char *textId) {
	if (!Grim::g_driver || !Grim::g_grim || !Grim::g_localizer) return nullptr;
	Grim::TextObject *t = new Grim::TextObject();
	t->setDefaults(&Grim::g_grim->_sayLineDefaults);
	t->setDuration(0); // n'expire jamais seul : detruit par dcSubDestroy
	Grim::Color c(255, 255, 255);
	t->setFGColor(c);
	t->setIsSpeech();
	if (Grim::g_grim->getMode() == Grim::GrimEngine::SmushMode) {
		t->setX(640 / 2);
		t->setY(40);
	}
	t->setText(Grim::g_localizer->localize(textId), false);
	Grim::g_driver->createTextObject(t);
	DcSub *h = new DcSub;
	h->t = t;
	return h;
}

int dcSubQuads(void *sub, DcSubQuad *out, int max) {
	if (!sub || !Grim::g_driver) return 0;
	const DcSub *h = (const DcSub *)sub;
	if (!h->t) return 0;
	return static_cast<Grim::GfxPVR *>(Grim::g_driver)->subtitleQuads((Grim::TextObject *)h->t, out, max);
}

void dcSubDiag(void *sub, char *buf, int n) {
	buf[0] = 0;
	if (!sub || !Grim::g_driver || !((DcSub *)sub)->t) return;
	static_cast<Grim::GfxPVR *>(Grim::g_driver)->subtitleDiag((Grim::TextObject *)((DcSub *)sub)->t, buf, n);
}

// vrai si le texte existe encore (pas detruit par le jeu)
bool dcSubAlive(void *sub) { return sub && ((DcSub *)sub)->t; }

void dcSubDestroy(void *sub) {
	if (!sub) return;
	DcSub *h = (DcSub *)sub;
	Grim::TextObject *t = h->t;
	if (t) {
		if (Grim::g_driver) Grim::g_driver->destroyTextObject(t); // createTextObject appele ici, pas par draw()
		delete t;
	}
	delete h;
}

// patch mpegsub (engines/grim/movie/bink.cpp) : sous-titres demandes par le jeu pour la video en cours
extern bool g_dcMpegShowSubs;
bool dcSubWanted() { return g_dcMpegShowSubs; }

// dc_mpeg.cpp, debut d'une video (fil du moteur, depuis StartMovie) : RAM du moteur qu'il sait reprendre seul
// rendue (costumes et animations gardes en cache, ramasse-miettes Lua) ; elle se reconstitue a la demande ensuite.
namespace Grim { void emiAnimKeepClear(); } // emi/animationemi.cpp (patch animkeep)
extern "C" unsigned int emiModelEvict(int urgent); // emi/modelemi.cpp (patchs meshevict, meshevict2)
// 12/12 : dernier recours de la memoire epuisee (dc_console.cpp, dc_luazone_api.inc ; fil du moteur seulement) :
// costumes et animations gardes en cache rendus, comme avant une video, sans le ramasse-miettes Lua (on peut etre au
// milieu d'un script).
extern "C" void dcOomEngineRelease() {
	Grim::Actor::emiDropAllCaches();
	Grim::emiAnimKeepClear();
}

void dcVideoRamRelease() {
	Grim::Actor::emiDropAllCaches();
	Grim::emiAnimKeepClear();
	Grim::lua_collectgarbage(0);
	// 06/12 (Lua Bar, grog dans la chaudiere : video melt jamais jouee) : video plein ecran (StartMovie met le moteur en
	// mode Smush, le decor n'est plus dessine) -> geometrie de tous les modeles rendue (decor courant compris : ~800 Ko
	// au Lua Bar), relue du disque au premier dessin apres la video
	if (Grim::g_grim && Grim::g_grim->getMode() == Grim::GrimEngine::SmushMode) {
		const unsigned int b = emiModelEvict(3);
		fprintf(stderr, "MPEG : video plein ecran : %u Ko de modeles 3D rendus (relus apres la video)\n", b / 1024);
	}
}
#endif
