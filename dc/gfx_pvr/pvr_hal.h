/* ORDRE DE DESSIN : TinyGL dessine tout dans l'ordre des appels (peintre) et les images 2D ignorent la profondeur.
 * La HAL KOS doit donc utiliser UNE seule liste PVR (TR, tri automatique desactive = ordre de soumission),
 * avec comparaison de profondeur "toujours" sans ecriture pour la 2D et "plus grand" avec ecriture pour la 3D.
 * Couche d'abstraction materielle du rendu PVR : GfxPVR ne parle qu'a cette interface.
 * - PvrHalNull (ici) : implementation PC qui compte/enregistre les appels (tests).
 * - PvrHalKos (a ecrire) : pvr_mem_malloc / pvr_txr_load / pvr_prim sur Dreamcast. */
#ifndef PVR_HAL_H
#define PVR_HAL_H
#include <stdlib.h>
#include <stdint.h>
#include <vector>
#include <stdio.h>
#include "pvr_tex.h"
#include "pvr_math.h"

struct PvrQuad {
	uint32_t tex;          // handle de texture
	float x, y, w, h;      // rectangle ecran en pixels (640x480)
	float u0, v0, u1, v1;  // coordonnees de texture normalisees [0,1]
	bool useDepth;         // false = image 2D : pas de test/ecriture de profondeur (ordre d'appel = ordre de dessin)
	float z;               // 1/w si useDepth
	uint32_t argb;         // teinte
	bool blend;            // melange alpha
};

// Sommet tel que l'attend le TA (pvr_vertex_t de KOS) ; drapeaux : sommet ou dernier sommet d'une bande.
struct PvrRawVert { uint32_t flags; float x, y, z, u, v; uint32_t argb, oargb; };
enum : uint32_t { kPvrVtx = 0xe0000000u, kPvrVtxEol = 0xf0000000u };

class PvrHal {
public:
	virtual ~PvrHal() {}
	// data : w*h uint16 deja twiddled. Retourne 0 en cas d'echec (VRAM pleine).
	virtual uint32_t texCreate(int w, int h, PvrTex::Fmt fmt, const uint16_t *twiddled) = 0;
	virtual void texDestroy(uint32_t tex) = 0;
	// Texture w x h depuis une image lineaire sw x sh (le reste de la texture a 0), twiddlee en route. Par defaut :
	// tampon de la taille de la texture ; la HAL KOS ecrit directement en VRAM (textes des menus, tas presque plein).
	virtual uint32_t texCreateFromLinear(int w, int h, PvrTex::Fmt fmt, const uint16_t *src, int sw, int sh) {
		uint16_t *tw = (uint16_t *)calloc((size_t)w * h, 2);
		if (!tw) return 0;
		PvrTex::twiddlePart16(tw, w, h, src, sw, sh);
		const uint32_t t = texCreate(w, h, fmt, tw);
		free(tw);
		return t;
	}
	// Texture w x h dont chaque ligne (w texels) est fournie par row(ctx, y, out) au moment de l'ecrire. Par defaut :
	// tampon de la taille de la texture ; la HAL KOS ecrit directement en VRAM (vignettes des parties, tas morcele).
	virtual uint32_t texCreateFromRows(int w, int h, PvrTex::Fmt fmt, void (*row)(void *ctx, int y, uint16_t *out), void *ctx) {
		uint16_t *lin = (uint16_t *)malloc((size_t)w * h * 2);
		if (!lin) return 0;
		for (int y = 0; y < h; y++) row(ctx, y, lin + (size_t)y * w);
		const uint32_t t = texCreateFromLinear(w, h, fmt, lin, w, h);
		free(lin);
		return t;
	}
	// Texture VQ deja encodee (tools/emi_animvq.py) : dictionnaire de 256 x 4 texels 16 bits (2 Ko) puis un indice par
	// bloc 2x2 en ordre twiddled ; copie brute de bytes octets (multiple de 32). 0 : refusee (la HAL ne sait pas, VRAM).
	virtual uint32_t texCreateVq(int w, int h, PvrTex::Fmt fmt, const void *data, size_t bytes) {
		(void)w; (void)h; (void)fmt; (void)data; (void)bytes; return 0;
	}
	// Categorie d'une texture, pour la repartition de la VRAM au journal (patch vramstat)
	enum TexCat { kCatOther = 0, kCatDecor, kCatModel, kCatAnim, kCatText, kCatLinear, kCatCount };
	virtual void texSetCategory(uint32_t tex, int cat) { (void)tex; (void)cat; }
	// Marque une texture comme pouvant etre liberee de la VRAM si elle est pleine (decors non affiches depuis longtemps).
	virtual void texSetEvictable(uint32_t tex) { (void)tex; }
	// echantillonnage au plus proche (textes dessines pixel pour pixel : nets, sans flou bilineaire)
	virtual void texSetNearest(uint32_t tex) { (void)tex; }
	// coordonnees bornees aux bords (texture non repetee) : sans cela le filtrage bilineaire melange le bord oppose
	virtual void texSetClamp(uint32_t tex) { (void)tex; }
	// faux si la texture a ete evincee (VRAM rendue) : le decor doit etre renvoye avant d'etre dessine
	virtual bool texResident(uint32_t tex) { (void)tex; return true; }
	virtual void texTouch(uint32_t tex) { (void)tex; } // "dessinee a cette image" : pas candidate a l'eviction
	// diagnostic : 1 identifiant valide, 2 en VRAM, 4 evincee, 8 vue de capture, 16 evictable
	virtual int texState(uint32_t tex) { return tex ? 3 : 0; }
	// numero unique de la creation qui occupe l'identifiant (0 : aucune) : un identifiant garde trop longtemps
	// (rendu puis recycle pour une autre texture) se reconnait a son numero change
	virtual uint32_t texGen(uint32_t tex) { return tex; }
	virtual size_t vramFree() const { return 0; }       // VRAM libre (journal)
	virtual uint32_t frameCount() const { return 0; }   // images commencees depuis le debut
	// En-tete de polygone (32 octets, liste TR, melange alpha, sans profondeur) pour dessiner la texture hors du
	// fil d'images de la HAL (cinematiques MPEG, dc_mpeg.cpp) ; faux si la texture n'est pas en VRAM.
	virtual bool texPolyHeader(uint32_t tex, void *hdr32) { (void)tex; (void)hdr32; return false; }
	// Texture RGB565 lineaire (non twiddled, w et h puissances de 2) pour les videos, mise a jour a chaque image.
	virtual uint32_t texCreateLinear(int w, int h) { return texCreate(w, h, PvrTex::RGB565, nullptr); }
	virtual void texUploadLinear(uint32_t tex, const uint16_t *src, int w, int h, int srcPitchBytes) { (void)tex; (void)src; (void)w; (void)h; (void)srcPitchBytes; }
	// Texture YUV422 remplie par le convertisseur YUV materiel a partir de plans 4:2:0 (w et h multiples de 16).
	// Renvoie 0 / false si non supporte (la video passe alors par la conversion logicielle en RGB).
	virtual uint32_t texCreateYuv(int w, int h) { (void)w; (void)h; return 0; }
	virtual bool texUploadYuv420(uint32_t tex, const uint8_t *y, const uint8_t *u, const uint8_t *v, int w, int h, int yPitch, int uvPitch) {
		(void)tex; (void)y; (void)u; (void)v; (void)w; (void)h; (void)yPitch; (void)uvPitch; return false;
	}
	// Copie une zone de l'image affichee (RGBA 8 bits, lignes de haut en bas). false si impossible.
	virtual bool readScreen(int x, int y, int w, int h, uint8_t *rgba) { (void)x; (void)y; (void)w; (void)h; (void)rgba; return false; }
	// Texture designant le rectangle (x,y,w,h) de l'image affichee, obtenue en rejouant cette image dans une
	// texture par le PVR (rendu en texture). 0 si impossible (on retombe alors sur readScreen).
	virtual uint32_t texCreateScreenView(int x, int y, int w, int h) { (void)x; (void)y; (void)w; (void)h; return 0; }
	// Image precedente rejouee en texture RGB565 1024x512 (640x480 utiles), lisible par le CPU ; nullptr si impossible.
	// older : avant-derniere image, seulement entre endFrame et beginFrame
	virtual const uint16_t *captureScreen(bool older = false) { (void)older; return nullptr; }
	// Echelle de la capture : 0 = 640x480 dans 1024x512, 1 = mi-resolution (320x240 dans 512x256)
	virtual int captureShift() const { return 0; }
	virtual void drawQuad(const PvrQuad &q) = 0;
	// Triangle Gouraud (sommets deja projetes en pixels ecran, z = 1/w). tex = 0 : sans texture.
	virtual void drawTri(uint32_t tex, const PvrMath::ScreenVert v[3], bool blend) = 0;
	// Bandes de triangles : n sommets, eol[i] non nul sur le dernier sommet de chaque bande (le triangle k d'une bande
	// est forme des sommets k, k+1, k+2). Par defaut : decoupage en triangles (implementation de test).
	virtual void drawStrips(uint32_t tex, const PvrMath::ScreenVert *v, const uint8_t *eol, int n, bool blend) {
		int start = 0;
		for (int i = 0; i < n; i++) {
			if (!eol[i]) continue;
			for (int k = start; k + 2 <= i; k++) {
				const PvrMath::ScreenVert t[3] = { v[k], v[k + 1], v[k + 2] };
				drawTri(tex, t, blend);
			}
			start = i + 1;
		}
	}
	// Bandes ecrites directement au format du TA (sans ScreenVert intermediaire) : reserve n sommets apres l'en-tete
	// d'etat ; nullptr si indisponible (l'appelant repasse par drawStrips). Aucun autre dessin avant stripCommit,
	// qui garde les `used` premiers sommets (le dernier de chaque bande avec kPvrVtxEol).
	virtual PvrRawVert *stripReserve(uint32_t tex, bool blend, int n) { (void)tex; (void)blend; (void)n; return nullptr; }
	virtual void stripCommit(int used, int tris) { (void)used; (void)tris; }
	// Meme chose avec les faces arriere eliminees par le PVR (bandes completes des modeles, patch facestrips) ;
	// nullptr si indisponible (l'appelant repasse par le test logiciel triangle par triangle).
	virtual PvrRawVert *stripReserveCull(uint32_t tex, bool blend, int n) { (void)tex; (void)blend; (void)n; return nullptr; }
	// Envoi direct (facon DCA3, pvr_dr) : apres directBegin (en-tete d'etat envoye, store queues reservees pour le TA),
	// chaque sommet part aussitot avec son drapeau de fin de bande, sans tampon en RAM. Aucun autre dessin avant
	// directEnd. false : indisponible (mode enregistre, capture, null HAL) -> stripReserve.
	virtual bool directBegin(uint32_t tex, bool blend) { (void)tex; (void)blend; return false; }
	// Melange additif (src*alpha + dst) applique aux dessins avec melange tant qu'il est actif (materiaux EMI
	// BlendAdditive : rayons de lumiere, reflets d'eau). Remis a false par l'appelant apres la face.
	virtual void setAdditive(bool on) { (void)on; }
	virtual void directVert(const PvrRawVert &v, bool eol) { (void)v; (void)eol; }
	virtual void directEnd(int verts, int tris) { (void)verts; (void)tris; }
	// Bandes completes ecrites par l'appelant directement dans les store queues (patch stripdirect) : en-tete d'etat
	// envoye (depth comme stripReserveDepth : 1 normal, 3 avec culling), renvoie la base des SQ reservees pour le TA,
	// ou nullptr (indisponible). Terminer par directEnd.
	virtual uint32_t *directBeginStrip(uint32_t tex, bool blend, int depth) { (void)tex; (void)blend; (void)depth; return nullptr; }
	// Variante : blendMode 0 = opaque, 1 = alpha, 2 = additif (src*alpha + dst) ; depth = test/ecriture de profondeur.
	virtual void drawTriMode(uint32_t tex, const PvrMath::ScreenVert v[3], int blendMode, bool depth) { (void)depth; drawTri(tex, v, blendMode != 0); }
	virtual size_t vramUsed() const = 0;
	// Cycle de frame : beginFrame() ouvre la scene et la liste, endFrame() la termine (le PVR rend en arriere-plan).
	virtual void beginFrame() {}
	// attend la fin du rendu de la scene precedente par le PVR (texture qu'elle lit sur le point d'etre reecrite)
	virtual void waitRenderDone() {}
	virtual void endFrame() {}
	// Image sans nouveau dessin (flipBuffer opportuniste) : pause du moteur si le PVR est tenu par une video MPEG
	virtual void idleFrame() {}
	// Cadence reguliere : au plus une scene toutes les vbl trames d'affichage (0 = libre). gfx_pvr.cpp la met a 2
	// pendant l'inventaire (objets qui tournent : images a intervalles egaux plutot que 16,7 / 33,3 ms melangees).
	virtual void setPace(unsigned vbl) { (void)vbl; }
	virtual void setClearColor(float r, float g, float b) { (void)r; (void)g; (void)b; }
};

// Implementation PC de test : compte tout, ne dessine rien. Affiche des statistiques sur stderr
// (ligne "PVRSTAT") toutes les 600 images quand PVR_STATS est defini : verifie sans console que le moteur
// tient dans le budget VRAM (vramLimit) et donne la charge de polygones par image.
class PvrHalNull : public PvrHal {
public:
	struct Tex { int w, h; PvrTex::Fmt fmt; bool live; };
	std::vector<Tex> texs;
	std::vector<PvrQuad> quads;
	struct Tri { uint32_t tex; PvrMath::ScreenVert v[3]; bool blend; };
	std::vector<Tri> tris;
	size_t vramLimit;
	int frames = 0;
	// statistiques
	size_t vramPeak = 0, quadsFrame = 0, trisFrame = 0, quadsMax = 0, trisMax = 0;
	int texFails = 0, texLive = 0;
	size_t used = 0;
	PvrHalNull() : vramLimit(8u << 20) { texs.push_back({0, 0, PvrTex::ARGB1555, false}); }
	uint32_t texCreate(int w, int h, PvrTex::Fmt fmt, const uint16_t *) override {
		if (used + PvrTex::bytes(w, h) > vramLimit) { texFails++; return 0; }
		texs.push_back({w, h, fmt, true}); texLive++;
		used += PvrTex::bytes(w, h); if (used > vramPeak) vramPeak = used;
		return (uint32_t)texs.size() - 1;
	}
	void texDestroy(uint32_t t) override { if (t && t < texs.size() && texs[t].live) { texs[t].live = false; texLive--; used -= PvrTex::bytes(texs[t].w, texs[t].h); } }
	void drawQuad(const PvrQuad &q) override { quads.push_back(q); }
	void drawTri(uint32_t tex, const PvrMath::ScreenVert v[3], bool blend) override { Tri t; t.tex = tex; t.blend = blend; for (int i = 0; i < 3; i++) t.v[i] = v[i]; tris.push_back(t); }
	void endFrame() override {
		frames++;
		quadsFrame = quads.size(); trisFrame = tris.size();
		if (quadsFrame > quadsMax) quadsMax = quadsFrame;
		if (trisFrame > trisMax) trisMax = trisFrame;
#ifdef PVR_STATS
		if (frames % 600 == 1 || frames < 3)
			fprintf(stderr, "PVRSTAT frame %d : quads %zu (max %zu) tris %zu (max %zu) | textures %d, VRAM %zu Ko (pic %zu Ko, limite %zu Ko) | refus VRAM %d\n",
			        frames, quadsFrame, quadsMax, trisFrame, trisMax, texLive, vramUsed() / 1024, vramPeak / 1024, vramLimit / 1024, texFails);
#endif
		quads.clear(); tris.clear(); // ne pas accumuler d'image en image
	}
	size_t vramUsed() const override { return used; }
};
#endif
