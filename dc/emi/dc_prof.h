#ifndef DC_PROF_H
#define DC_PROF_H
#include <stdint.h>
void dc_prof_start(); // a appeler depuis le fil principal
// Fil de fond (decodage video, dc_backend.cpp) : echantillonne aussi quand *busy est vrai (lignes PROFBG / PROFBGPC)
void dc_prof_bg(void *thread, volatile int *busy);
// Image lente (pvr_hal_kos.cpp) : echantillons de la periode [t0, t1] (ms, timer_ms_gettime64) ecrits au journal
void dc_prof_slow(uint64_t t0, uint64_t t1, const char *why);
#endif
