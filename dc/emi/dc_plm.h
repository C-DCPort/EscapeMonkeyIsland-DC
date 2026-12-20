/* pl_mpeg sur la Dreamcast : fichiers par l'API de KOS, memoire par malloc. A inclure avant pl_mpeg.h. */
#ifndef DC_PLM_H
#define DC_PLM_H
#include <kos.h>
#include <stdlib.h>
#include <string.h>

#define PLM_FILE_TYPE                 file_t
#define PLM_FILE_INVALID_HANDLE       FILEHND_INVALID
#define PLM_FILE_OPEN(fn)             fs_open((fn), O_RDONLY)
#define PLM_FILE_CLOSE(fh)            dcPlmClose((fh))
#define PLM_FILE_SEEK(fh, off, st)    dcPlmSeek((fh), (off), (st))
#define PLM_FILE_READ(fh, buf, size)  dcPlmRead((fh), (buf), (size))
#define PLM_SLICE_HOOK()              dcPlmSliceHook()

/* lecture chronometree (dc_plm.c) : temps passe a lire le disque pendant une video */
#ifdef __cplusplus
extern "C" {
#endif
ssize_t dcPlmRead(file_t f, void *buf, size_t n);
off_t dcPlmSeek(file_t f, off_t off, int whence);
off_t dcPlmTell(file_t f);
int dcPlmClose(file_t f);
void dcPlmSliceHook(void);
extern volatile uint64_t g_dcPlmRaUs, g_dcPlmRaMaxUs;
extern volatile unsigned g_dcPlmYields;
extern volatile uint64_t g_dcPlmReadUs, g_dcPlmReadMaxUs, g_dcPlmReadBytes;
extern volatile unsigned g_dcPlmReads, g_dcPlmReadWaits;
extern volatile int g_dcPlmVerify, g_dcPlmBounce;
extern volatile unsigned g_dcPlmVfyBlocks, g_dcPlmVfyBad, g_dcPlmVfyFirst, g_dcPlmOverruns;
/* taille des anneaux de pl_mpeg (fichier, video), fixee par le lecteur avant plm_create : 128 Ko, 64 Ko pour les
   videos reduites jouees en cours de partie (RAM) */
extern size_t g_dcPlmBufCap;
/* anneau des paquets video (19/12, journal 023 : video gmrr en fond coupee apres 57 images, l'anneau de 64 Ko de la
   512x384 devait passer a 128 Ko pour une grosse image et le bloc a ete refuse : fin de la video) : 128 Ko des
   l'ouverture, sauf pour la reduite (64 Ko) */
extern size_t g_dcPlmVidCap;
/* Memoire des images de la video (pl_mpeg, anneau du lecteur), alignee sur 32 : tas d'abord, puis la reserve de la
   sauvegarde (432 Ko d'un seul tenant, inutilisee pendant une video ; tout y est rendu a la fin de la video et ses
   blocs libres se recollent : rien n'y reste morcele). dcVidFree rend aussi les blocs de malloc. */
void *dcVidAlloc(size_t n);
void dcVidFree(void *p);
/* 06/12 (journal 028, melt du Lua Bar : essai de la 448x336 reussi, puis "Out of memory for frames" dans pl_mpeg) :
   les plans Y / Cr / Cb obtenus par l'essai de la taille choisie (probeVideoRam) sont gardes (dcVidKeep) et rendus
   par dcVidAlloc a la premiere demande de meme taille ; le reste est rendu au tas par dcVidKeepFlush. */
void dcVidKeep(void *p, size_t n);
void dcVidKeepFlush(void);
extern volatile unsigned g_dcVidKeepHits;
extern volatile unsigned g_dcVidArenaBytes, g_dcVidArenaBlocks; /* pris dans la reserve (en cours) */
struct plm_t;
/* rows : debut de chaque rangee de macroblocs de l'image cible (morceaux separes, 04/12 nuit) */
void dcPlmSetTarget(struct plm_t *plm, uint32_t **rows);
unsigned dcPlmSetSkipB(struct plm_t *plm, int skip);
int dcPlmRefCheck(struct plm_t *plm, int store, int *which, unsigned *offset);
int dcPlmLastWasB(struct plm_t *plm);
void dcPlmSetOwnDisplays(struct plm_t *plm, uint32_t *a, uint32_t *b, uint32_t *c);
/* programme de test dc/mpegtest : alimentation depuis la memoire (dc_plm.c) */
extern volatile int g_dcPlmSqCopy;
typedef struct { const uint8_t *p; size_t left; int how; } dc_test_src;
struct plm_buffer_t;
void dcPlmTestLoad(struct plm_buffer_t *self, void *user);
void dcPlmTestWrite(struct plm_buffer_t *self, void *user);
#ifdef __cplusplus
}
#endif
#define PLM_FILE_TELL(fh)             dcPlmTell((fh))

#define PLM_MALLOC(sz)       malloc(sz)
#define PLM_FREE(p)          dcVidFree(p)
#define PLM_REALLOC(p, sz)   realloc((p), (sz))
#define PLM_MEMZERO(p, sz)   memset((p), 0, (sz))
#define PLM_MEMALIGN(a, sz)  dcVidAlloc(sz) /* alignee sur 32 (pl_mpeg ne demande que 32) */

/* lecture du disque par blocs plus gros que les 32 Ko par defaut (moins de commandes au lecteur) */
#define PLM_BUFFER_DEFAULT_SIZE (g_dcPlmBufCap)
#define PLM_VID_BUFFER_DEFAULT_SIZE (g_dcPlmVidCap)
#define PLM_FILE_READ_MAX (32 * 1024) /* par remplissage de l'anneau : voir plm_buffer_load_file_callback */

#include "pl_mpeg.h"
#endif
