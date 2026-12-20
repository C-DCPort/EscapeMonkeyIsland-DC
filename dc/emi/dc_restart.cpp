// Chargement d'une partie en cours de jeu par redemarrage du programme (01/12, journaux : chaque chargement en jeu
// laisse le tas un peu plus morcele ; au 3e, la reconstruction de la partie manquait de place et la console
// s'arretait). Le jeu relit son propre executable sur le disque (/cd/EMI/EMIDC.BIN, copie non brouillee de
// 1ST_READ.BIN, ecrite par build.sh), y inscrit le nom de la partie a charger, et le relance comme
// arch_exec de KOS. Au demarrage suivant, dc_ps_run (dc_menu.lua) trouve ce nom (DcResumeSave) et charge la partie
// directement, sans l'ecran Press Start ni la grille : tas neuf, comme un chargement depuis l'ecran titre.
//
// Pendant la lecture (2 a 3 s), l'image "Chargement en cours" reste a l'ecran ; le fichier est range en VRAM au-dela
// des tampons d'image (2 Mo et plus). Le materiel est arrete juste avant le saut, sans effacer la VRAM.
#include <kos.h>
#include <arch/arch.h>
#include <kos/cache.h>
#include <dc/spu.h>
#include <dc/pvr.h>
#include <dc/wdt.h>
#include <dc/maple.h>
#include <dc/cdrom.h>
#include <dc/g2bus.h>
#include <dc/vblank.h>
#include <dc/asic.h>
#include <dc/sound/sound.h>
#include <arch/timer.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "dc_savemem.h"

extern "C" {
// startup.S / execasm.s de KOS (utilises par arch_exec_at, exec.c)
extern uint32_t _arch_old_sr, _arch_old_vbr, _arch_old_stack, _arch_old_fpscr;
extern uint32_t _arch_exec_template[], _arch_exec_template_values[], _arch_exec_template_end[];
}
extern volatile uint32_t g_dcBeatGame; // dc_console.cpp : chien de garde
extern volatile int g_dcSndHalt, g_dcSndParked; // dc_backend.cpp : fil du son gare
void dc_log_flush_now(); // dc_console.cpp

// Emplacement dans .data (initialise : present dans le fichier binaire, a l'adresse - 0x8c010000) : le programme
// relance le lit tel que l'ancien l'a inscrit dans l'image avant le saut.
struct DcResumeSlot {
	char magic[16];
	char name[48];
};
static const char kIdle[16] = "EMIDC-RESUME-0";
static const char kArmed[16] = "EMIDC-RESUME-1";
extern "C" {
__attribute__((used, aligned(4))) volatile DcResumeSlot g_dcResumeSlot = { "EMIDC-RESUME-0", "" };
}

static const char *kImage = "/cd/EMI/EMIDC.BIN";
static const uint32_t kLoadAddr = 0x8c010000u;
static const uint32_t kVramImage = 0xa5200000u; // VRAM vue 32 bits, apres les tampons d'image
static const uint32_t kVramEnd = 0xa5800000u;

// Nom de la partie a charger si ce demarrage est une relance (une seule fois), sinon nullptr
// (espace Grim : declares dans engines/grim/emi/lua_v2.cpp, patch restartload)
namespace Grim {
const char *dcResumeName() {
	static bool done = false;
	static char name[48];
	if (done)
		return nullptr;
	done = true;
	if (memcmp((const void *)g_dcResumeSlot.magic, kArmed, sizeof kArmed) != 0)
		return nullptr;
	memcpy(name, (const void *)g_dcResumeSlot.name, sizeof name);
	name[sizeof name - 1] = 0;
	memcpy((void *)g_dcResumeSlot.magic, kIdle, sizeof kIdle);
	if (!name[0])
		return nullptr;
	fprintf(stderr, "EMI-DC : relance pour charger %s\n", name);
	return name;
}
bool dcRestartForLoad(const char *save);
} // namespace Grim

[[noreturn]] static void dcJump(uint32_t src, uint32_t len) {
	uintptr_t tstart = (uintptr_t)_arch_exec_template, tend = (uintptr_t)_arch_exec_template_end,
		tvals = (uintptr_t)_arch_exec_template_values;
	const size_t tcount = (tend - tstart) / 4;
	uint32_t buffer[64];
	if (tcount > 64)
		arch_reboot();
	uint32_t *values = &buffer[(tvals - tstart) / 4];
	for (size_t i = 0; i < tcount; i++)
		buffer[i] = _arch_exec_template[i];
	values[0] = src;                         // source (VRAM)
	values[1] = 0xa0000000u | (kLoadAddr & 0x1fffffffu); // destination (P2, comme arch_exec)
	values[2] = len / 4;
	values[3] = _arch_old_stack;
	dcache_wback_range((uintptr_t)buffer, tcount * 4);
	icache_sync_range((uintptr_t)buffer, tcount * 4);
	__asm__ __volatile__("ldc   %0,sr\n" : : "z"(_arch_old_sr) : "memory");
	__asm__ __volatile__("ldc   %0,vbr\n" : : "z"(_arch_old_vbr) : "memory");
	__asm__ __volatile__("lds   %0,fpscr\n" : : "z"(_arch_old_fpscr) : "memory");
	typedef void (*Tramp)(void) __attribute__((noreturn));
	((Tramp)(void *)buffer)();
}

// false : relance impossible (fichier absent ou different du programme en cours), rien n'a ete touche
bool Grim::dcRestartForLoad(const char *save) {
	const size_t nl = save ? strlen(save) : 0;
	if (!nl || nl >= sizeof(g_dcResumeSlot.name)) return false;
	file_t f = fs_open(kImage, O_RDONLY);
	if (f == FILEHND_INVALID) {
		fprintf(stderr, "EMI-DC : relance impossible (%s absent) : chargement sans relance\n", kImage);
		return false;
	}
	const uint32_t size = (uint32_t)fs_total(f);
	const uint32_t len = (size + 3) & ~3u;
	const uint32_t slotOff = (uint32_t)(uintptr_t)&g_dcResumeSlot - kLoadAddr;
	char probe[16];
	bool same = size > slotOff + sizeof(DcResumeSlot) && kVramImage + len <= kVramEnd &&
		fs_seek(f, slotOff, SEEK_SET) == (off_t)slotOff && fs_read(f, probe, sizeof probe) == (ssize_t)sizeof probe &&
		!memcmp(probe, kIdle, sizeof kIdle);
	if (!same) {
		fs_close(f);
		fprintf(stderr, "EMI-DC : relance impossible (%s : %u octets, different du programme) : chargement sans relance\n",
			kImage, (unsigned)size);
		return false;
	}
	// tampon aligne sur 32 octets (lectures du disque en DMA, sans recopie secteur par secteur)
	enum { kBuf = 64 * 1024 };
	void *raw = dc_save_alloc(kBuf + 32);
	if (!raw) raw = malloc(kBuf + 32);
	if (!raw) { fs_close(f); return false; }
	uint32_t *buf = (uint32_t *)(((uintptr_t)raw + 31) & ~(uintptr_t)31);
	fprintf(stderr, "EMI-DC : relance du jeu pour charger %s (%u Ko relus)\n", save, (unsigned)(size / 1024));
	const uint64_t t0 = timer_ms_gettime64();
	// a partir d'ici, pas de retour. Ce fil passe devant tous les autres ; le fil du son se gare puis le son de KOS
	// est arrete (journal du 01/12 : sans cela, puce son et fils de lecture de la musique encore actifs pendant la
	// relecture -> 30 s d'ecran fige, puis son absent et blocage apres la relance)
	thd_set_prio(thd_get_current(), 1);
	g_dcSndHalt = 1;
	for (int i = 0; i < 40 && !g_dcSndParked; i++)
		thd_sleep(5);
	// (journal du 01/12, 10e : pvr_shutdown et snd_shutdown ici, fils encore actifs, retires : tout l'arret se fait
	// apres la lecture, interruptions coupees, comme arch_exec de KOS)
	fs_seek(f, 0, SEEK_SET);
	volatile uint32_t *dst = (volatile uint32_t *)kVramImage;
	uint32_t done = 0;
	while (done < size) {
		uint32_t want = size - done;
		if (want > kBuf) want = kBuf;
		const ssize_t got = fs_read(f, buf, want);
		if (got <= 0) arch_reboot(); // disque illisible : redemarrage complet plutot qu'un programme a moitie copie
		const uint32_t words = ((uint32_t)got + 3) / 4;
		for (uint32_t i = 0; i < words; i++)
			dst[i] = buf[i];
		dst += words;
		done += (uint32_t)got;
		g_dcBeatGame = g_dcBeatGame + 1;
	}
	fs_close(f);
	// nom de la partie inscrit dans l'image relancee (mots de 32 bits : la VRAM ne prend pas d'ecriture plus petite)
	DcResumeSlot s;
	memset(&s, 0, sizeof s);
	memcpy(s.magic, kArmed, sizeof kArmed);
	memcpy(s.name, save, nl);
	const uint32_t *sw = (const uint32_t *)(const void *)&s;
	volatile uint32_t *slot = (volatile uint32_t *)(kVramImage + slotOff);
	for (uint32_t i = 0; i < sizeof s / 4; i++)
		slot[i] = sw[i];
	fprintf(stderr, "EMI-DC : programme relu en %u ms, relance\n", (unsigned)(timer_ms_gettime64() - t0));
	dc_log_flush_now();
	// Arret comme arch_exec de KOS (interruptions coupees d'abord, plus aucun autre fil), sans les destructeurs
	// globaux ni les systemes de fichiers. PAS hardware_shutdown : son vid_shutdown remet le mode video par vid_init,
	// qui efface TOUTE la VRAM (vid_empty) -> l'image relue en VRAM devenait des zeros et le saut plantait la console
	// (journal du 01/12, 10e). Ses autres etapes sont faites une par une ; pas de pvr_shutdown non plus (meme
	// vid_empty) : le PVR est seulement remis a zero, le programme relance refait vid_init et pvr_init.
	irq_disable();
	wdt_disable();
	snd_shutdown();
	maple_shutdown();
	cdrom_shutdown();
	g2_dma_shutdown();
	spu_shutdown();
	PVR_SET(PVR_RESET, PVR_RESET_ALL);
	PVR_SET(PVR_RESET, PVR_RESET_NONE);
	vblank_shutdown();
	asic_shutdown();
	timer_shutdown();
	dcJump(kVramImage, len);
}
