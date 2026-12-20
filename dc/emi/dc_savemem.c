// Reserve de la sauvegarde : voir dc_savemem.h
#include "dc_savemem.h"
#include <string.h>
#ifdef _arch_dreamcast
#include <kos/irq.h>
#define LOCK() const irq_mask_t old_ = irq_disable()
#define UNLOCK() irq_restore(old_)
#else
#define LOCK() do {} while (0)
#define UNLOCK() do {} while (0)
#endif

// Blocs mis bout a bout dans la reserve : en-tete de 16 octets (taille du bloc en-tete compris, libre ou pris,
// signature), premier bloc libre assez grand (premier trouve depuis le debut : les petits blocs restent devant).
// Bloc rendu : fusionne avec ses voisins libres (parcours depuis le debut, quelques dizaines de blocs au plus).
typedef struct { uint32_t size, used, magic, pad; } Blk;
#define MAGIC 0x5A7E5AFEu
#define ALIGN 16u

static uint8_t *g_base = 0;
static size_t g_size = 0, g_used = 0, g_peak = 0;
static unsigned g_fails = 0;

int dc_save_arena_setup(void *mem, size_t size) {
	if (!mem || size < 4096) return 0;
	const uintptr_t a = ((uintptr_t)mem + ALIGN - 1) & ~(uintptr_t)(ALIGN - 1);
	size -= a - (uintptr_t)mem;
	size &= ~(size_t)(ALIGN - 1);
	g_base = (uint8_t *)a;
	g_size = size;
	Blk *b = (Blk *)g_base;
	b->size = (uint32_t)size; b->used = 0; b->magic = MAGIC; b->pad = 0;
	g_used = g_peak = 0;
	return 1;
}

void *dc_save_alloc(size_t n) {
	if (!g_base || !n || n > g_size) return 0;
	const size_t need = (n + sizeof(Blk) + ALIGN - 1) & ~(size_t)(ALIGN - 1);
	void *r = 0;
	LOCK();
	for (uint8_t *q = g_base; q < g_base + g_size; q += ((Blk *)q)->size) {
		Blk *b = (Blk *)q;
		if (b->used || b->size < need) continue;
		if (b->size - need >= sizeof(Blk) + 64) { // reste assez grand : coupe en deux
			Blk *rest = (Blk *)(q + need);
			rest->size = b->size - (uint32_t)need; rest->used = 0; rest->magic = MAGIC; rest->pad = 0;
			b->size = (uint32_t)need;
		}
		b->used = 1;
		g_used += b->size;
		if (g_used > g_peak) g_peak = g_used;
		r = b + 1;
		break;
	}
	if (!r) g_fails++;
	UNLOCK();
	return r;
}

int dc_save_owns(const void *p) {
	return g_base && (const uint8_t *)p > g_base && (const uint8_t *)p < g_base + g_size;
}

size_t dc_save_size(const void *p) {
	if (!dc_save_owns(p)) return 0;
	const Blk *b = (const Blk *)p - 1;
	return b->magic == MAGIC ? b->size - sizeof(Blk) : 0;
}

void dc_save_free(void *p) {
	if (!dc_save_owns(p)) return;
	Blk *b = (Blk *)p - 1;
	if (b->magic != MAGIC || !b->used) return; // pas un bloc de la reserve (ou deja rendu)
	LOCK();
	b->used = 0;
	g_used -= b->size;
	// fusion des blocs libres voisins
	Blk *prev = 0;
	for (uint8_t *q = g_base; q < g_base + g_size;) {
		Blk *c = (Blk *)q;
		if (!c->used && prev && !prev->used) {
			prev->size += c->size;
			c->magic = 0;
			q = (uint8_t *)prev + prev->size;
			continue;
		}
		prev = c;
		q += c->size;
	}
	UNLOCK();
}

void dc_save_arena_stats(size_t *size, size_t *used, size_t *peak, size_t *largest, unsigned *fails) {
	size_t big = 0;
	LOCK();
	for (uint8_t *q = g_base; g_base && q < g_base + g_size; q += ((Blk *)q)->size)
		if (!((Blk *)q)->used && ((Blk *)q)->size - sizeof(Blk) > big) big = ((Blk *)q)->size - sizeof(Blk);
	if (size) *size = g_size;
	if (used) *used = g_used;
	if (peak) *peak = g_peak;
	if (largest) *largest = big;
	if (fails) *fails = g_fails;
	UNLOCK();
}

void dc_save_arena_reset_peak(void) { g_peak = g_used; }
