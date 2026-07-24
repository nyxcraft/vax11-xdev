/*
 * apsim_mem.h -- part of apsim.c: one translation unit, #included in order
 * (see apsim.c); NOT a standalone header.
 *
 * Sparse 2-level guest page table over the 4 GB VA space, and SVR2
 * shared-memory attachments that point guest pages straight into a host
 * SysV segment (so attached processes and host fork() share bytes).
 */
/* ---- guest memory: sparse 2-level page table over the 4 GB VA space ---- */
#define PGBITS 12
#define PGSZ (1u << PGBITS)
#define PGMASK (PGSZ - 1)
#define L1BITS 10
#define L2BITS (32 - PGBITS - L1BITS)	 /* 10 */
static unsigned char **L1[1u << L1BITS]; /* [1024] -> [1024] -> page */

static unsigned char *
pageptr(uint32_t va, int alloc)
{
	uint32_t i1 = va >> (PGBITS + L2BITS);
	uint32_t i2 = (va >> PGBITS) & ((1u << L2BITS) - 1);
	unsigned char **l2 = L1[i1];
	if (!l2) {
		if (!alloc)
			return 0;
		l2 = calloc(1u << L2BITS, sizeof *l2);
		L1[i1] = l2;
	}
	if (!l2[i2]) {
		if (!alloc)
			return 0;
		l2[i2] = calloc(PGSZ, 1);
	}
	return l2[i2];
}

static void fault(uint32_t va, const char *what);

/* ---- SVR2 shared-memory attachments ------------------------------------ *
 * An attached segment's guest pages POINT INTO a host SysV segment (host
 * shmat): the page-table entries for the attach range are set to host
 * addresses inside that mapping, so every guest process attached to the
 * same id reads and writes the same physical bytes -- and a real host
 * fork() inherits the attachment SHARED, exactly as SVR2 fork does, while
 * ordinary (calloc'd) guest memory stays private.  The bookkeeping exists
 * so these foreign pointers are never free()d and exec detaches. */
#define SHMATT_MAX 16
static struct shmatt {
	uint32_t gva, npg;
	unsigned char *host;
	int id;
} Shmatt[SHMATT_MAX];
static uint32_t Shm_next = 0x50000000u; /* kernel-chosen attach addresses */

static int
shm_att_of(uint32_t va) /* attachment covering va, or -1 */
{
	int i;
	for (i = 0; i < SHMATT_MAX; i++)
		if (Shmatt[i].host && va - Shmatt[i].gva < Shmatt[i].npg * PGSZ)
			return i;
	return -1;
}

/* point va's page-table slot at an arbitrary host page (shm attach), or,
 * with p==0, forget the slot WITHOUT freeing (detach: the memory belongs
 * to the host segment, not malloc).  Installing over a previously touched
 * private page frees that page. */
static void
set_page(uint32_t va, unsigned char *p)
{
	uint32_t i1 = va >> (PGBITS + L2BITS);
	uint32_t i2 = (va >> PGBITS) & ((1u << L2BITS) - 1);
	unsigned char **l2 = L1[i1];
	if (!l2) {
		if (!p)
			return;
		l2 = calloc(1u << L2BITS, sizeof *l2);
		L1[i1] = l2;
	}
	if (p && l2[i2] && shm_att_of(va) < 0)
		free(l2[i2]);
	l2[i2] = p;
}

/* free every allocated guest page (used by exec to start a fresh image) */
static void
mem_reset(void)
{
	uint32_t i, j;
	int k;
	for (i = 0; i < (1u << L1BITS); i++) {
		unsigned char **l2 = L1[i];
		if (!l2)
			continue;
		for (j = 0; j < (1u << L2BITS); j++) {
			uint32_t va = (i << (PGBITS + L2BITS)) | (j << PGBITS);
			if (l2[j] && shm_att_of(va) < 0)
				free(l2[j]); /* skip foreign */
		}
		free(l2);
		L1[i] = 0;
	}
	for (k = 0; k < SHMATT_MAX; k++) /* exec detaches every attachment */
		if (Shmatt[k].host) {
			shmdt(Shmatt[k].host);
			Shmatt[k].host = 0;
		}
}

static unsigned char
rb(uint32_t va)
{
	unsigned char *p = pageptr(va, 0);
	/* an unmapped page reads as zero: bss and fresh stack are
	 * zero-filled memory in a real address space, and the guest never
	 * sees a fault for touching them.  (Writes allocate on demand.) */
	if (!p)
		return 0;
	return p[va & PGMASK];
}
uint32_t g_watch; /* APSIM_WATCH: report writes into [g_watch,g_watch+4) */
uint32_t g_pc;	  /* current instruction PC, for watchpoint reporting */
static void
wb(uint32_t va, unsigned char v)
{
	unsigned char *p = pageptr(va, 1);
	if (g_watch && va >= g_watch && va < g_watch + 4)
		fprintf(stderr, "[watch %08x <- %02x @pc=%08x  (was %02x)]\n", va, v, g_pc, p[va & PGMASK]);
	p[va & PGMASK] = v;
}
static uint32_t
r32(uint32_t va)
{
	return rb(va) | (rb(va + 1) << 8) | (rb(va + 2) << 16) | ((uint32_t)rb(va + 3) << 24);
}
static uint16_t
r16(uint32_t va)
{
	return rb(va) | (rb(va + 1) << 8);
}
static void
w32(uint32_t va, uint32_t v)
{
	wb(va, v);
	wb(va + 1, v >> 8);
	wb(va + 2, v >> 16);
	wb(va + 3, v >> 24);
}
static void
w16(uint32_t va, uint16_t v)
{
	wb(va, v);
	wb(va + 1, v >> 8);
}

/* copy between host and guest */
static void
guest_read(uint32_t va, void *dst, size_t n)
{
	unsigned char *d = dst;
	while (n--)
		*d++ = rb(va++);
}
static void
guest_write(uint32_t va, const void *src, size_t n)
{
	const unsigned char *s = src;
	while (n--)
		wb(va++, *s++);
}
