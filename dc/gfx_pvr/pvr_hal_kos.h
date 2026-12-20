/* PvrHal pour KallistiOS (Dreamcast). N'est compile que dans l'environnement KOS (sh-elf). */
#ifndef PVR_HAL_KOS_H
#define PVR_HAL_KOS_H
#include "pvr_hal.h"
#include <vector>

struct PvrHalKosTex {
	void *ptr; int w, h; int fmt; bool live; bool evictable = false; bool evicted = false; uint32_t last = 0; uint32_t gen = 0;
	// "Vue" : sous-rectangle de la surface de capture d'ecran (pas de VRAM propre) ; u' = u0 + u * su.
	bool view = false; float u0 = 0.f, v0 = 0.f, su = 1.f, sv = 1.f;
	// Texture "stride" (videos YUV) : lignes de stride pixels au lieu de w ; taille VRAM reelle en octets (0 : w x h).
	int stride = 0; uint32_t sz = 0;
	bool nearest = false; // filtre au plus proche (textes)
	bool clamp = false;   // UV bornees (textures non repetees : sprites, effets)
	uint8_t cat = 0;      // PvrHal::TexCat (repartition de la VRAM au journal)
};
inline size_t pvrTexBytes(const PvrHalKosTex &t) { return t.sz ? t.sz : PvrTex::bytes(t.w, t.h); }

class PvrHalKos : public PvrHal {
public:
	// 02/12 : VRAM pretee au codeur LZMA de la sauvegarde (decor evince s'il le faut, recharge ensuite) ; rendue par
	// pvr_mem_free. Hors image seulement (sauvegarde, fil du jeu).
	void *borrowVram(size_t bytes) { return allocVram(bytes, true); }
	PvrHalKos();
	~PvrHalKos() override;
	// Initialise le PVR : une seule liste (TR, tri automatique desactive => ordre de soumission). Video deja en 640x480.
	bool init();
	// Lecteur de cinematiques MPEG (dc_mpeg.cpp) qui tient le PVR depuis son propre fil : la scene ouverte est
	// terminee, puis le moteur ne soumet plus rien (dessins jetes, images vides) jusqu'a hold(false).
	void hold(bool on);
	// VRAM libre d'au moins bytes (video qui demarre) : materiaux inutilises, puis decor (pas dessine pendant la video,
	// recharge ensuite), meme dessine a l'image precedente
	void makeRoom(size_t bytes);
	void idleFrame() override;
	void setPace(unsigned vbl) override { _pace = vbl; }
	void shutdown();

	uint32_t texCreate(int w, int h, PvrTex::Fmt fmt, const uint16_t *twiddled) override;
	void texDestroy(uint32_t tex) override;
	uint32_t texCreateVq(int w, int h, PvrTex::Fmt fmt, const void *data, size_t bytes) override;
	void texSetCategory(uint32_t tex, int cat) override { if (tex && tex < _tex.size()) _tex[tex].cat = (uint8_t)cat; }
	void texSetEvictable(uint32_t tex) override { if (tex && tex < _tex.size()) _tex[tex].evictable = true; }
	void texSetNearest(uint32_t tex) override { if (tex && tex < _tex.size()) _tex[tex].nearest = true; }
	void texSetClamp(uint32_t tex) override { if (tex && tex < _tex.size()) _tex[tex].clamp = true; }
	bool texResident(uint32_t tex) override { return tex && tex < _tex.size() && _tex[tex].live; }
	void texTouch(uint32_t tex) override { if (tex && tex < _tex.size()) _tex[tex].last = _frame; }
	uint32_t texGen(uint32_t tex) override { return tex && tex < _tex.size() && (_tex[tex].live || _tex[tex].evicted) ? _tex[tex].gen : 0; }
	int texState(uint32_t tex) override {
		if (!tex || tex >= _tex.size()) return 0;
		const PvrHalKosTex &t = _tex[tex];
		return 1 | (t.live ? 2 : 0) | (t.evicted ? 4 : 0) | (t.view ? 8 : 0) | (t.evictable ? 16 : 0);
	}
	bool texPolyHeader(uint32_t tex, void *hdr32) override;
	void drawQuad(const PvrQuad &q) override;
	void drawTri(uint32_t tex, const PvrMath::ScreenVert v[3], bool blend) override;
	void drawStrips(uint32_t tex, const PvrMath::ScreenVert *v, const uint8_t *eol, int n, bool blend) override;
	void drawTriMode(uint32_t tex, const PvrMath::ScreenVert v[3], int blendMode, bool depth) override;
	PvrRawVert *stripReserve(uint32_t tex, bool blend, int n) override;
	PvrRawVert *stripReserveCull(uint32_t tex, bool blend, int n) override;
	PvrRawVert *stripReserveDepth(uint32_t tex, bool blend, int n, int depth);
	void stripCommit(int used, int tris) override;
	bool directBegin(uint32_t tex, bool blend) override;
	uint32_t *directBeginStrip(uint32_t tex, bool blend, int depth) override;
	void directVert(const PvrRawVert &v, bool eol) override {
		uint32_t *d = _dqBase + ((_dqN++ & 1) << 3); // alterne SQ0 / SQ1
		const uint32_t *s = (const uint32_t *)&v;
		d[0] = eol ? kPvrVtxEol : kPvrVtx;
		d[1] = s[1]; d[2] = s[2]; d[3] = s[3]; d[4] = s[4]; d[5] = s[5]; d[6] = s[6]; d[7] = s[7];
		__asm__ __volatile__("pref @%0" : : "r"(d) : "memory"); // 32 octets vers le TA
	}
	void directEnd(int verts, int tris) override;
	size_t vramUsed() const override { return _used; }
	size_t vramFree() const override;
	uint32_t frameCount() const override { return _frame; }
	void beginFrame() override;
	void endFrame() override;
	void setClearColor(float r, float g, float b) override;
	uint32_t texCreateFromLinear(int w, int h, PvrTex::Fmt fmt, const uint16_t *src, int sw, int sh) override;
	uint32_t texCreateFromRows(int w, int h, PvrTex::Fmt fmt, void (*row)(void *ctx, int y, uint16_t *out), void *ctx) override;
	uint32_t texCreateLinear(int w, int h) override;
	void texUploadLinear(uint32_t tex, const uint16_t *src, int w, int h, int srcPitchBytes) override;
	uint32_t texCreateYuv(int w, int h) override;
	bool texUploadYuv420(uint32_t tex, const uint8_t *y, const uint8_t *u, const uint8_t *v, int w, int h, int yPitch, int uvPitch) override;
	void waitRenderDone() override; // rend la main tout de suite si rien n'est en cours
	bool readScreen(int x, int y, int w, int h, uint8_t *rgba) override;
	uint32_t texCreateScreenView(int x, int y, int w, int h) override;
	const uint16_t *captureScreen(bool older = false) override;
	int captureShift() const override { return capShift(); }

private:
	// Conversion YUV lancee et pas encore attendue (macroblocs voulus, debut) : l'attente se fait au prochain envoi
	// au TA (polygones, fin d'image, image video suivante), pendant que le processeur continue le decodage.
	uint32_t _yuvWant = 0;
	uint64_t _yuvT0 = 0;
	void yuvSync();
	// Emet un en-tete de polygone seulement si l'etat change (texture / melange / profondeur).
	void setState(uint32_t tex, int blend, int depth);
	void setAdditive(bool on) override { _additive = on; }
	bool _additive = false;
	// Ouvre la scene PVR au premier dessin de l'image (permet un rendu en texture entre deux images).
	void ensureScene();
	// Envoi au TA d'un bloc de 32 octets, recopie dans l'enregistrement de l'image (rejoue pour les captures).
	void *recSlot();
	void prim32(const void *d);
	// Envoi groupe au TA : les blocs sont ecrits dans l'enregistrement de l'image puis envoyes par paquets
	// (un appel pvr_prim pour ~48 blocs au lieu d'un par sommet). _sent : premier bloc pas encore envoye.
	void flushPrims();
	inline void afterSlot() { if (_recN[_recCur] - _sent >= 48) flushPrims(); }
	uint32_t _sent = 0;
	uint32_t _resBase = 0; // premier bloc reserve par stripReserve
	uint32_t *_dqBase = nullptr; // store queues reservees (sq_lock) entre directBegin et directEnd
	unsigned _dqN = 0;
	bool _dqOpen = false;
	bool _directFaces = false; // EMI_FACEDIRECT=1 (Makefile) : faces envoyees sommet par sommet (log 017 : plus lent)
	void emitV(float x, float y, float z, float u, float v, uint32_t argb, bool eol);
	bool renderCapture(bool older = false);
	enum { kRecMax = 10240 }; // blocs de 32 octets par image (320 Ko, x2) : mode enregistre (EMI_RECORD)
	// Mode direct (defaut) : un seul tampon de passage de 4096 blocs (128 Ko) vide au fur et a mesure dans le TA ;
	// rien n'est garde pour la fin de l'image. Captures (transitions, vignettes) : copie de l'image affichee.
	enum { kStageMax = 4096 };
	bool _direct = true;
	uint32_t _recCap = kRecMax;
	bool captureFromFramebuffer();
	uint8_t *_rec[2] = { nullptr, nullptr };
	uint32_t _recN[2] = { 0, 0 };
	bool _recOk[2] = { false, false };
	int _recCur = 0;
	bool _sceneOpen = false;
	const PvrHalKosTex *_curView = nullptr; // vue de la texture courante (transformation des u,v)
	void *_cap = nullptr; int _capViews = 0; uint32_t _capFrame = 0xffffffffu;
	// Mode direct (patch caphalf) : capture a mi-resolution, 320x240 utiles dans une texture 512x256 (256 Ko au lieu
	// de 1 Mo, sans eviction du decor ni purge de materiaux en pleine image)
	int capShift() const { return _direct ? 1 : 0; }
	uint32_t capW() const { return 1024u >> capShift(); }
	uint32_t capH() const { return 512u >> capShift(); }
	uint32_t capBytes() const { return capW() * capH() * 2; }

	std::vector<PvrHalKosTex> _tex;
	std::vector<uint32_t> _free;
	size_t _used;
	uint32_t _nCreate = 0, _nDestroy = 0, _frame = 0, _nEvict = 0, _nFragAlloc = 0, _nFragTries = 0;
	bool evictOne();
	void *allocVram(size_t bytes, bool canEvict = true);
	void *allocVramTry(size_t bytes, bool canEvict, uint32_t &fails);
	uint32_t addTex(const PvrHalKosTex &t);
	bool texUsable(uint32_t tex) const { return tex < _tex.size() && _tex[tex].live; }
	bool _inFrame;
	uint32_t _curTex; int _curBlend, _curDepth; // -1 = inconnu
	// statistiques affichees toutes les ~3 s sur la sortie d'erreur (console Flycast)
	uint64_t _stT0 = 0, _stFrameStart = 0, _stSubmit = 0, _stWait = 0, _stEngine = 0, _stLastEnd = 0;
	unsigned _pace = 0;      // setPace : trames d'affichage minimum entre deux scenes (0 = libre)
	uint32_t _paceVbl = 0;   // compteur de trames (pvr_get_stats) au debut de la scene precedente
	uint32_t _paceWaits = 0, _paceMs = 0; // PVRSTAT : scenes retenues par la cadence, temps passe a attendre
	// cadence automatique (19/12) : 2 trames par image quand le travail d'une image depasse souvent une trame
	unsigned _autoPace = 0;  // 0 libre, 2 retenue
	uint64_t _busyUs0 = 0;   // debut du travail de l'image precedente (apres l'attente de cadence)
	uint32_t _apN = 0, _apSlow = 0, _apFast = 0, _apOn = 0, _apOff = 0, _apFrames = 0;
	uint32_t _vblHist[5] = {}; // PVRSTAT : trames d'affichage entre deux debuts de scene (0, 1, 2, 3, 4 et plus)
	// compteur PMU 1 (mot bas) par partie de l'image : moteur (hors rendu), rendu (scene ouverte), dernier releve
	uint32_t _pmuEng = 0, _pmuRen = 0, _pmuLast = 0, _pmuStart = 0;
	uint32_t _stFrames = 0, _stQuads = 0, _stTris = 0, _stHdr = 0, _stVerts = 0;
	uint32_t _genNext = 0; // numeros de creation (texGen)
	void reportVram(); // ligne "PVR VRAM par categorie" des rapports de 10 s (patch vramstat)
};
#endif
