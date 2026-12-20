/* Squelette GfxPVR : moteur de rendu PowerVR2 (Dreamcast) pour ScummVM grim (EMI).
 * Genere depuis gfx_base.h (62 virtuelles pures). Chaque fonction est un stub
 * "TODO(PVR)" ; le plan de portage est dans docs/gfx_pvr_plan.md.
 * A copier dans engines/grim/ (voir tools/pvr_check.sh pour la verification de syntaxe).
 */
#ifndef GRIM_GFX_PVR_H
#define GRIM_GFX_PVR_H

#include "engines/grim/gfx_base.h"
#include "pvr_hal.h"
#include "pvr_math.h"
#include "common/array.h"

namespace Grim {

class GfxPVR : public GfxBase {
public:
	GfxPVR(PvrHal *hal = nullptr);
	virtual ~GfxPVR();
	// Sous-titres des cinematiques MPEG (dc_mpeg.cpp) : quadrilateres des lignes d'un texte deja cree
	// (createTextObject) ; out : tableau de DcSubQuad (gfx_pvr.cpp). Rend le nombre de lignes ecrites.
	int subtitleQuads(const TextObject *text, void *out, int max);
	void subtitleDiag(const TextObject *text, char *buf, int n);

	void setupScreen(int screenW, int screenH) override;
	bool isHardwareAccelerated() override;
	bool supportsShaders() override;
	void setupCameraFrustum(float fov, float nclip, float fclip) override;
	void positionCamera(const Math::Vector3d &pos, const Math::Vector3d &interest, float roll) override;
	void positionCamera(const Math::Vector3d &pos, const Math::Matrix4 &rot) override;
	Math::Matrix4 getModelView() override;
	Math::Matrix4 getProjection() override;
	void clearScreen() override;
	void clearDepthBuffer() override;
	void flipBuffer(bool opportunistic = false) override;
	void getScreenBoundingBox(const Mesh *mesh, int *x1, int *y1, int *x2, int *y2) override;
	void getScreenBoundingBox(const EMIModel *mesh, int *x1, int *y1, int *x2, int *y2) override;
	void getActorScreenBBox(const Actor *actor, Common::Point &p1, Common::Point &p2) override;
	void startActorDraw(const Actor *act) override;
	void finishActorDraw() override;
	void setShadow(Shadow *shadow) override;
	void drawShadowPlanes() override;
	void setShadowColor(byte r, byte g, byte b) override;
	void getShadowColor(byte *r, byte *g, byte *b) override;
	void set3DMode() override;
	void translateViewpointStart() override;
	void translateViewpoint(const Math::Vector3d &vec) override;
	void rotateViewpoint(const Math::Angle &angle, const Math::Vector3d &axis) override;
	void rotateViewpoint(const Math::Matrix4 &rot) override;
	void translateViewpointFinish() override;
	void drawEMIModelFace(const EMIModel *model, const EMIMeshFace *face) override;
	void drawModelFace(const Mesh *mesh, const MeshFace *face) override;
	void drawSprite(const Sprite *sprite) override;
	void enableLights() override;
	void disableLights() override;
	void createTexture(Texture *texture, const uint8 *data, const CMap *cmap, bool clamp) override;
	void selectTexture(const Texture *texture) override;
	void destroyTexture(Texture *texture) override;
	void createBitmap(BitmapData *bitmap) override;
	void drawBitmap(const Bitmap *bitmap, int x, int y, uint32 layer = 0) override;
	void destroyBitmap(BitmapData *bitmap) override;
	void createFont(Font *font) override;
	void destroyFont(Font *font) override;
	void createTextObject(TextObject *text) override;
	void drawTextObject(const TextObject *text) override;
	void destroyTextObject(TextObject *text) override;
	Bitmap * getScreenshot(int w, int h, bool useStored) override;
	void storeDisplay() override;
	void copyStoredToDisplay() override;
	void dimScreen() override;
	void dimRegion(int x, int y, int w, int h, float level) override;
	void irisAroundRegion(int x1, int y1, int x2, int y2) override;
	void drawEmergString(int x, int y, const char *text, const Color &fgColor) override;
	void loadEmergFont() override;
	void drawRectangle(const PrimitiveObject *primitive) override;
	void drawDimPlane() override;
	void fillRect2D(float x, float y, float w, float h, uint32_t argb, bool blend);
	void drawLine(const PrimitiveObject *primitive) override;
	void drawPolygon(const PrimitiveObject *primitive) override;
	const Graphics::PixelFormat getMovieFormat() const override;
	void prepareMovieFrame(Graphics::Surface *frame) override;
	void drawMovieFrame(int offsetX, int offsetY) override;
	void releaseMovieFrame() override;
	const char * getVideoDeviceName() override;
	void createSpecialtyTextureFromScreen(uint id, uint8 *data, int x, int y, int width, int height) override;
	void makeScreenTextures() override;
	bool specialtyFromScreenView(uint id, int x, int y, int width, int height);
	bool createSpecialtyTextureRows(uint id, int width, int height, void (*row)(void *ctx, int y, uint16 *out), void *ctx) override;
	void setBlendMode(bool additive) override;
	void setupLight(Light *light, int lightId) override;
	void turnOffLight(int lightId) override;

	// tuile de decor 256x256 (16 ou 32 bits) -> texture PVR ; 0 si echec
	// tileNo : rang de la tuile dans le .til (VQ precalculee, patch tilvq) ; -1 : jamais en VQ
	uint32_t uploadTile(const Graphics::Surface &s, const char *name, int index, int count, int tileNo = -1);
	uint32_t uploadTileVq(const Graphics::Surface &s, const char *name, int tileNo);
	void reloadEvictedTiles(BitmapData *bitmap); // tuiles de decor evincees (VRAM pleine) : relues depuis le .til
	// Patch animvq : texture d'un materiau anime depuis son .pvq (VQ precalculee) ; faux si refusee (le TGA sert alors)
	bool createTextureVq(Texture *texture, const uint8 *pvq, uint32 size, bool clamp);

private:
	static const int kMaxLights = 8;
	struct PvrLightState { bool on; int type; float color[3], pos[3], dir[3], penumbra; };
	PvrLightState _lights[kMaxLights];
	bool _lightsOn;
	PvrHal *_hal;
	uint32_t _curTex;       // texture selectionnee (handle PvrHal)
	bool _blendAdditive = false; // materiau EMI additif (setBlendMode)
	Common::Array<uint32_t> _shadowRgb; // couleur de l'ombre par sommet (passe d'ombre, chemin rapide)
	uint32_t _shadowRgbVal = 0, _shadowRgbN = 0;
	const void *_shadowActor = nullptr; uint32_t _shadowFrame = 0; bool _shadowSkip = false; // une ombre par acteur et par image
	bool _curTexAlpha;      // la texture courante a de l'alpha
	PvrMath::MatrixStack _ms;   // matrices modelview / projection
	float _alpha;               // alpha global de l'acteur courant
	const Actor *_currentActor;
	bool _cullFaces;
	byte _shadowR, _shadowG, _shadowB;
	// vignette de sauvegarde : image du jeu memorisee a l'ouverture du menu (storeDisplay), en blocs moyennes
	// kThumb : miniatures des decors (secours) ; kCap : vignette capturee (128x96, la taille enregistree)
	static const int kThumbW = 40, kThumbH = 30;
	static const int kCapW = 128, kCapH = 96; // cases de 5x5 points de l ecran
	uint16 _thumb[kCapW * kCapH];
	bool _thumbValid;
	bool _thumbDeferred = false; // capture a faire entre deux images (flipBuffer)
	bool captureThumb(bool older = false);
	bool fallbackThumb(const char *why);
	void thumbFromBg(const uint16 *bg);
	// miniature du dernier decor charge (calculee a la lecture des tuiles) : vignette de secours quand la capture
	// d'ecran est illisible (Flycast sans copie des textures rendues en VRAM)
	uint16 _bgThumb[kThumbW * kThumbH], _bgWork[kThumbW * kThumbH];
	uint8 _bgWorkL[kThumbW * kThumbH]; // couche qui a donne chaque case (0 = premier plan, gagne sur les autres)
	int _bgCover;
	bool _bgValid;
	// miniature de chaque decor lu (meme calcul) et dernier decor dessine (couche 0) : la vignette de secours est
	// celle du decor a l'ecran, et non celle du dernier decor lu (souvent un autre plan, ou un autre lieu)
	struct BgThumb { const BitmapData *bmp; uint16 *pix; };
	Common::Array<BgThumb> _bgThumbs; // quelques decors charges a la fois : recherche lineaire
	const BitmapData *_lastBg = nullptr;
	uint16 *bgThumbOf(const BitmapData *b);
public:
	void bgThumbTile(BitmapData *bitmap, int index, const Graphics::Surface &tile);
private:
	uint32_t _movieTex = 0;     // texture video (lineaire RGB565)
	uint32_t _osdTex = 0;       // message a l'ecran (dc_osd, dc_console.cpp) : texture 512 x 32
	unsigned _osdVer = 0;       // version du message deja chargee dans _osdTex
	uint32_t _perfTex = 0;      // jauges de performance (dc_perf_bitmap, dc_console.cpp) : texture 512 x 128
	unsigned _perfVer = 0;
	bool _paced = false; // cadence reguliere demandee a la HAL (inventaire ouvert)
	void drawOsd();
	void drawPerf();
	// Cache des positions clip par sommet : chaque sommet d'un modele n'est transforme qu'une fois par image
	// (au lieu d'une fois par triangle qui l'utilise), avec la matrice projection*modelview combinee.
	const void *_xfModel = nullptr;
	uint32_t _xfFrame = 0, _xfGen = 1, _frameNo = 0;
	float _xfMv[16], _xfPr[16];
	alignas(8) float _mvp[16];
	Common::Array<uint32_t> _xfStamp; // taille de reference des caches par sommet (plus ecrit par sommet)
	// Fiche ecran de 16 octets par sommet (x, y ecran, 1/w, drapeaux 0/1/2 en bits) : position et drapeaux dans la
	// meme ligne de cache (2 sommets par ligne). _xfS4 : debut aligne sur 32 octets dans _xfScr.
	Common::Array<float> _xfScr;
	float *_xfS4 = nullptr;
	bool _xfAllOk = false; // patch allok : tous les sommets du modele en cours devant le plan proche et sains
	Common::Array<uint16> _pendTri;
#ifdef EMI_DC
	void buildFaceStrips(const EMIMeshFace *face, const uint16 *idx);
#endif // triangles des bandes a decouper (plan proche) : chemin general (facestrips)
	Common::Array<uint32_t> _xfCol;   // ARGB empaquete par sommet
	Common::Array<uint32_t> _xfColStamp; // _xfColGen quand la couleur est a jour
	uint32_t _xfColGen = 1;
	float _xfColAlpha = -1.f;         // alpha et eclairage de la derniere generation de couleurs
	bool _xfColNoLight = false;
	// Bandes de triangles en construction pour la face en cours (drawEMIModelFace)
	Common::Array<PvrMath::ScreenVert> _stripV;
	Common::Array<uint8_t> _stripEol;
	uint _stripN = 0;
	PvrMath::StripBuilder _strip;
	PvrRawVert *_raw = nullptr; // sommets ecrits directement dans l'enregistrement du HAL (stripReserve), sinon _stripV
	uint _rawN = 0, _rawStart = 0, _rawTris = 0;
	void stripPush(const EMIModel *model, uint16 index, bool textured);
	void stripBreak();
	void stripFlush(uint32_t tex, bool blend);
	int _movieW = 0, _movieH = 0, _movieTW = 0, _movieTH = 0;
	bool _movieYuv = false;      // texture video au format YUV422 (convertisseur materiel)
	bool _movieYuvFresh = false; // l'image courante a deja ete envoyee en YUV (ignorer la surface RGB)
	// Anneau de textures YUV : le decodeur peut avoir jusqu'a 2 images d'avance (absorbe les images lourdes).
	enum { kRing = 8 }; // cinematiques plein ecran : autant de textures que la VRAM en laisse (video-mem)
	uint32_t _ringTex[kRing] = { 0, 0, 0, 0, 0, 0, 0, 0 };
	int _ringFrame[kRing] = { -1, -1, -1, -1, -1, -1, -1, -1 };
	int64_t _ringDrawnAt[kRing] = { -1, -1, -1, -1, -1, -1, -1, -1 }; // _frameNo de la derniere scene qui a affiche ce tampon
	int _ringN = 0, _ringWrittenFor = -1;
	uint32_t _movieDrawnAt = 0;
	// Images decodees en attente d'un tampon de l'anneau (patch binkthread), dans l'ordre. Une image attend soit dans
	// les plans du decodeur Bink (ram < 0 : deux jeux de plans qui alternent, valides tant qu'il ne decode pas
	// par-dessus, donc au plus 2), soit recopiee dans un tampon en RAM (ram = son numero ; 460 Ko en 640x480),
	// alloue seulement s'il reste assez de memoire et rendu a la fin de la video. Les images en RAM sont toujours
	// les plus anciennes de la file (recopie dans l'ordre).
	struct PendYuv { const uint8_t *y, *u, *v; int w, h, yPitch, uvPitch, fr, ram; };
	enum { kRam = 12, kPend = 2 + kRam }; // 12 au plus, selon la RAM libre (video-mem)
	PendYuv _pend[kPend];
	int _nPend = 0;
	uint8_t *_ramBuf[kRam] = {};  // alignes sur 32 octets (copies SH4ZAM)
	void *_ramRaw[kRam] = {};     // blocs alloues (a liberer)
	bool _ramUsed[kRam] = {};
	size_t _ramSize = 0;
	int _ramN = 0;
	bool _ramRefused = false; // memoire insuffisante pour un tampon de plus : plus d'essai pendant cette video
	int ramGet(size_t bytes);
	bool pendToRam(PendYuv &p);
	void pendMigrate();
	void ramFreeAll();
	bool ringSlotFree(int fr) const;
	bool writeRing(const uint8_t *y, const uint8_t *u, const uint8_t *v, int w, int h, int yPitch, int uvPitch, int fr);
	void destroyRing();
public:
	bool uploadYuvFrame(const uint8_t *y, const uint8_t *u, const uint8_t *v, int w, int h, int yPitch, int uvPitch);
	bool flushPendingYuv(); // envoie les images en attente dont le tampon s'est libere ; vrai si plus rien n'attend
	void dropPendingYuv() { _nPend = 0; ramFreeAll(); }
	int pendingYuv() const { int n = 0; for (int i = 0; i < _nPend; i++) if (_pend[i].ram < 0) n++; return n; } // dans le decodeur
	int pendingYuvAll() const { return _nPend; }
	int ramFrames() const { return _ramN; }
	static int ramMax() { return kRam; }
	bool releaseIdleRing(); // video-mem : anneau d'une video qui n'est plus dessinee, rendu a la demande
private:
};

#ifdef EMI_GFX_PVR
GfxBase *emiCreatePvrRenderer(); // mesure PC : nullptr sauf si EMI_GFX=pvr
#endif

} // namespace Grim

#endif
