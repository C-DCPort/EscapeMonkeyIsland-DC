// Reserve de la sauvegarde (01/12) : un bloc pris d'un seul tenant au demarrage (tas encore propre) et reserve a la
// sauvegarde et a la lecture des parties (codeur / decodeur LZMA, dictionnaire, partie lue). Le reste du jeu n'y
// touche pas : elle ne se morcelle pas, et la sauvegarde ne depend plus de l'etat du tas. free() (dc_heap.cpp)
// reconnait ses blocs et les y rend. Allocation : premier bloc libre assez grand ; NULL si la reserve est pleine
// (l'appelant passe alors par le tas).
#ifndef DC_SAVEMEM_H
#define DC_SAVEMEM_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
// codeur LZMA ~366 Ko (fenetre 16 Ko) + dictionnaire predefini 32 Ko + sortie : tools/tests/savemem_test.sh
enum { DC_SAVE_ARENA_SIZE = 432 * 1024 };
int dc_save_arena_setup(void *mem, size_t size); // 1 si la reserve est en place
void *dc_save_alloc(size_t n);
int dc_save_owns(const void *p);
size_t dc_save_size(const void *p);               // taille demandee (arrondie), 0 si pas de la reserve
void dc_save_free(void *p);
void dc_save_arena_stats(size_t *size, size_t *used, size_t *peak, size_t *largest, unsigned *fails);
void dc_save_arena_reset_peak(void);
#ifdef __cplusplus
}
#endif
#endif
