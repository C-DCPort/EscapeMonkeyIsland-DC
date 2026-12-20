// Point d'entree Dreamcast : initialise le backend ScummVM puis lance EMI directement.
#define FORBIDDEN_SYMBOL_ALLOW_ALL
#include "common/scummsys.h"
#include "common/system.h"
#include "common/error.h"
#include <kos.h>
#include <sys/stat.h>
#include <dirent.h>
#include <malloc.h>
#include "dc_console.h"
#include "dc_prof.h"

#if defined(EMI_NOLOG) && defined(INIT_QUIET)
KOS_INIT_FLAGS(INIT_DEFAULT | INIT_QUIET); // EMI_NOLOG : KOS n'ecrit rien non plus (bandeau, peripheriques...)
#else
KOS_INIT_FLAGS(INIT_DEFAULT);
#endif

namespace Grim {
Common::Error emiDirectMain(const char *gamePath);
}
OSystem *OSystem_DC_create();
void dcVmuGate(const char *gamePath); // dc_vmu.cpp
void dcDisclaimer(const char *gamePath); // dc_vmu.cpp
void dcMpegInit(); // dc_mpeg.cpp : cinematiques MPEG-1 (prototype)

// Chemin du jeu sur le disque (GDEmu / DreamShell montent l'image sur /cd)
#ifndef EMI_GAME_PATH
#define EMI_GAME_PATH "/cd/EMI"
#endif

extern "C" int iso_reset(void) __attribute__((weak)); // fs_iso9660 de KOS (vide son cache de repertoires)

extern "C" void dc_save_arena_init(); // dc_heap.cpp

int main(int argc, char **argv) {
#ifdef EMI_NOLOG
	dbgio_disable(); // aucune sortie serie, quoi qu'il arrive (si INIT_QUIET n'existe pas dans cette version de KOS)
#endif
	// stdout (print() des scripts Lua) sans tampon : sinon ses lignes n'arrivent jamais dans le log Flycast
	setvbuf(stdout, nullptr, _IONBF, 0);
	// Tas : ne pas rendre la memoire au systeme des que le haut du tas se libere (sbrk a chaque image
	// pendant les videos et les changements de scene, sbrk apparaissait dans le profil) ; 256 Ko de marge par extension.
	mallopt(M_TRIM_THRESHOLD, 16 * 1024 * 1024);
	mallopt(M_TOP_PAD, 256 * 1024);
	dc_save_arena_init(); // reserve de la sauvegarde, d'un seul tenant tant que le tas est vide (dc_savemem.h)
	// Console texte a l'ecran (fb) : visible tant que le PVR n'est pas initialise, donc pour les erreurs de demarrage.
	dc_console_init();
	dc_log_async_init();
	dc_sd_init(); // adaptateur SD sur le port serie : journal en fichiers sur la carte
	// Ordonnanceur a 300 Hz au lieu de 100 (comme sm64-dc de jnmartin84) : les fils son, lecture anticipee de la
	// musique et disque reprennent la main toutes les 3,3 ms au plus au lieu de 10 ms
	thd_set_hz(300);
	dc_log("EMI DC : demarrage\n");
	dc_prof_start();
	g_system = OSystem_DC_create();
	// Donnees dans /cd/EMI (ISO) ou a la racine du disque (CDI cree par mkdcdisc -d)
	struct stat st;
	const char *path = (stat(EMI_GAME_PATH, &st) == 0) ? EMI_GAME_PATH : "/cd";
	dc_logf("EMI DC : donnees dans %s\n", path);
	{
		// Lecteur pas encore pret (Flycast « strict » : GD-ROM avec temps de recherche et etats occupes) : racine lue
		// vide. Nouveaux essais apres reinitialisation du lecteur et du cache iso9660 ; sans effet sinon.
		int n = 0, tries = 0;
		for (;;) {
			n = 0;
			DIR *d = opendir(path);
			if (d) {
				struct dirent *e;
				while ((e = readdir(d)) != NULL)
					n++;
				closedir(d);
			}
			if (n > 0 || tries >= 10)
				break;
			tries++;
			dc_logf("EMI DC : %s vide (%s), essai %d : reinitialisation du lecteur\n", path, d ? "aucune entree" : "illisible", tries);
			cdrom_reinit();
			if (iso_reset)
				iso_reset();
			thd_sleep(500);
		}
		dc_logf("EMI DC : %d entrees\n", n);
	}
	dcMpegInit();
	dcDisclaimer(path); // avertissement du debut : portage gratuit fait par des fans (dc_vmu.cpp)
	dcVmuGate(path); // pas de VMU / pas assez de place : ecran d'avertissement a confirmer (dc_vmu.cpp)
	Common::Error err = Grim::emiDirectMain(path);
	dc_logf("EMI DC : fin (code %d)\n", (int)err.getCode());
	// "Quitter" du menu : retour au menu du BIOS de la console (avant : boucle sans fin, image figee et plus aucune
	// touche). Une erreur de demarrage garde son message a l'ecran (console texte, PVR pas encore lance).
	if (err.getCode() == Common::kNoError) {
		fprintf(stderr, "EMI DC : retour au menu de la console\n");
		arch_menu();
	}
	for (;;)
		thd_sleep(1000);
	g_system->destroy();
	return err.getCode();
}
