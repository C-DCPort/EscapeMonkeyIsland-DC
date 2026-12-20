#ifndef DC_CONSOLE_H
#define DC_CONSOLE_H
// Console texte a l'ecran avec defilement (bfont sur vram_s), plus gestionnaire d'exceptions SH4 qui affiche PC/PR/pile.
void dc_console_init();
void dc_log_async_init(); // stdout/stderr vers un anneau vide par un fil de basse priorite (console serie de Flycast lente)
void dc_osd(int ms, const char *fmt, ...) __attribute__((format(printf, 2, 3))); // message a l'ecran pendant ms
void dc_sd_init();      // carte SD sur le port serie : montee sur /sd, journal ecrit en fichiers (sinon rien ne change)
bool dc_log_save_sd();   // journal sur la carte SD si montee (vrai si ecrit)
void dc_log_emergency();                     // erreur fatale : journal complet sur le port serie (une fois)
void dc_log(const char *msg);                  // ajoute du texte (decoupe aux \n et a la largeur de l'ecran)
void dc_logf(const char *fmt, ...);
extern "C" void dc_console_suspend();                     // a appeler avant pvr_init : la console ecrit dans vram_s, que le PVR utilise ensuite
#endif
