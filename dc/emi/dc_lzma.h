// Compression LZMA des sauvegardes VMU (LZMA SDK, domaine public, dc/third_party/lzma)
#ifndef DC_LZMA_H
#define DC_LZMA_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
// conteneur : "EMLZ", taille brute (32 bits petit-boutiste), 5 octets de proprietes LZMA, flux LZMA
enum { DC_LZMA_HEAD = 13 };
// *out alloue par malloc ; renvoie la taille ecrite, 0 si echec (memoire)
size_t dcLzmaPack(const uint8_t *in, size_t n, uint8_t **out);
// 1 si in commence par "EMLZ"
int dcLzmaIs(const uint8_t *in, size_t n);
// *out alloue par malloc, *outN = taille brute ; renvoie 0 si erreur
int dcLzmaUnpack(const uint8_t *in, size_t n, uint8_t **out, size_t *outN);

// Dictionnaire predefini (savedictN.bin sur le disque, voir dc_vmu.cpp) : conteneur "EMLD", taille brute (32 bits),
// 5 octets de proprietes, numero du dictionnaire (1 octet), taille du dictionnaire (16 bits), flux LZMA. Le
// dictionnaire est place dans la fenetre avant les donnees sans etre code : les chaines et structures deja vues
// dans les parties qui ont servi a le faire coutent quelques bits au lieu d'etre recodees.
enum { DC_LZMAD_HEAD = 16 };
// Partie en morceaux (ch[i], len[i]) ; dict NULL : "EMLZ", sinon "EMLD" avec ce dictionnaire. 0 si echec.
// 02/12 : morceaux d'entree hors de la RAM (memoire son, dc_vmu.cpp) : un pointeur NULL dans ch[] est demande a
// cette fonction au moment de le lire (lecture en avant, un morceau a la fois). NULL : tous les morceaux en RAM.
extern const uint8_t *(*g_dcLzChunkFetch)(size_t i);
size_t dcLzmaPackChunks(const uint8_t *const *ch, const size_t *len, size_t nch, const uint8_t *dict, size_t dictN,
	int dictId, uint8_t **out);
size_t dcLzmaPackDict(const uint8_t *in, size_t n, const uint8_t *dict, size_t dictN, int dictId, uint8_t **out);
// numero du dictionnaire d'une partie "EMLD", -1 si ce n'en est pas une
int dcLzmaDictId(const uint8_t *in, size_t n);
int dcLzmaUnpackDict(const uint8_t *in, size_t n, const uint8_t *dict, size_t dictN, uint8_t **out, size_t *outN);

// Decodage au fil de la lecture (01/12 : menu de chargement, "illisible" et vignettes refusees faute d'un bloc a la
// taille de la partie) : fenetre circulaire a la taille du dictionnaire LZMA (<= 64 Ko), la sortie est rendue par
// morceaux. in (EMLZ ou EMLD) doit rester valable jusqu'a dcLzmaStreamClose ; dict : dictionnaire predefini des
// parties EMLD (copie faite). Renvoie NULL si erreur (memoire, en-tete) ; *rawN = taille brute.
void *dcLzmaStreamOpen(const uint8_t *in, size_t n, const uint8_t *dict, size_t dictN, size_t *rawN);
// octets suivants (au plus want) ; renvoie le nombre ecrit, 0 a la fin ou si erreur (*err = 1)
size_t dcLzmaStreamRead(void *h, uint8_t *out, size_t want, int *err);
void dcLzmaStreamClose(void *h);
#ifdef __cplusplus
}
#endif
#endif
