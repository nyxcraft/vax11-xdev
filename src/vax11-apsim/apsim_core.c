/*
 * apsim_core.c -- the emulated VAX machine: guest memory (sparse page table)
 * and SVR2 shared memory, the register file / traps, the operand decoder, the
 * fetch/decode/execute loop, and the F/D/G/H floating-point and vector
 * dispatch.  This is the hot path, kept in one translation unit so the
 * interpreter inlines its accessors; it is the only unit that pulls in the
 * shared ISA and softfloat tables, so Optab et al. stay a single instance.
 */

#include "apsim.h"
#include "vaxisa.h" /* operand-signature tables (Optab, struct opnd, tybytes) */
#include "vaxfp.h"  /* bit-exact VAX F/D/G/H softfloat (no host float used) */

/* ---- guest memory: sparse 2-level page table over the 4 GB VA space ---- */
/* page/table geometry (PGBITS/PGSZ/PGMASK/L1BITS/L2BITS) lives in apsim.h */

unsigned char **L1[1u << L1BITS];     /* [1024] -> [1024] -> page */

/* ---- which guest addresses exist ---------------------------------------- *
 * A real kernel faults an access outside the process's mappings.  apsim used to
 * read ANY address as zero and allocate on ANY write, so a guest's wild pointer
 * silently "worked".  That hid the SIGSEGV a real VAX delivers -- precisely the
 * crash you run apsim (and its gdb channel) to reproduce -- and let a runaway
 * loop turn the 4 GB address space into host memory a page at a time.
 *
 * The regions below are the ones a guest may touch BEFORE the page exists:
 * demand-zero bss, fresh stack, and freshly mmap'd anonymous memory.  They are
 * registered by the loader, the stack setup and mmap.  Anything already mapped
 * stays valid whatever its origin, so this only ever rejects the FIRST touch of
 * a page nothing accounts for.
 */

int shm_att_of(uint32_t va);

#define NVREG 32
static struct {
	uint32_t lo, hi;
} MemReg[NVREG];
static int Nmemreg;

void
mem_region_add(uint32_t lo, uint32_t hi)
{
	if (hi <= lo)
		return;

	if (Nmemreg < NVREG) {
		MemReg[Nmemreg].lo = lo;
		MemReg[Nmemreg].hi = hi;
		Nmemreg++;
	}
	else
		fprintf(stderr, "apsim: guest memory-region table full, [%08x,%08x) not tracked\n", lo, hi);
}

void
mem_region_reset(void)
{
	Nmemreg = 0;
}

int
va_valid(uint32_t va)
{
	int k;

	if (va < Brk) /* the image and everything sbrk has handed out */
		return 1;

	/* The anonymous-mmap arena is a BUMP allocator, so everything handed out
	 * is one contiguous span -- one rule, rather than an entry per mmap.  The
	 * dynamic linker maps a shared library per DT_NEEDED, which would have
	 * overrun any fixed table (and did: entries were dropped silently, so
	 * ld.elf_so's own mappings then looked like wild pointers). */
	if (va >= GMMAP_BASE && va < NB_mmap_next)
		return 1;

	for (k = 0; k < Nmemreg; k++)
		if (va >= MemReg[k].lo && va < MemReg[k].hi)
			return 1;

	return shm_att_of(va) >= 0; /* SysV shared segments */
}

/* Set when a guest access names an address that does not exist.  Reported as
 * SIGSEGV by exec() once the current instruction is abandoned; see MemFaultVa.
 * Suppressed while a syscall marshals its arguments -- a bad pointer there
 * becomes EFAULT rather than a signal, which is the kernel's job and not the
 * fault machinery's.
 */

/* Per-LWP, like the condition codes, SigDepth and PreemptCtr beside them: apsim
 * runs one host thread per guest LWP and a blocking syscall DROPS the GIL, so a
 * sibling executes guest code while this one is still inside its syscall.  Held
 * process-wide these would cross-talk between LWPs -- a fault recorded by one
 * consumed by another's syscall_finish, failing an innocent call with EFAULT. */
_Thread_local int MemFault;
_Thread_local uint32_t MemFaultVa;
_Thread_local int InSyscall;
_Thread_local int SyscallFault; /* a syscall named a bad address -> EFAULT */
int MemChk; /* 0 while apsim itself is populating the address space (image load,
	     * stack setup); 1 once the guest is executing and a first touch of
	     * an unaccounted page really is the guest's own wild pointer.  This
	     * one IS process-wide: it describes the address space, which every
	     * LWP shares. */

static unsigned char *
pageptr(uint32_t va, int alloc)
{
	uint32_t i1 = va >> (PGBITS + L2BITS);
	uint32_t i2 = (va >> PGBITS) & ((1u << L2BITS) - 1);
	unsigned char **l2 = L1[i1];

	if (l2 && l2[i2])
		return l2[i2]; /* already mapped: the common path, unchanged */

	if (MemChk && !va_valid(va)) {
		if (InSyscall) {
			/* apsim is touching this on the GUEST's behalf while
			 * marshalling a syscall argument.  A kernel reports a bad
			 * address there as EFAULT rather than a signal, so record it
			 * and let syscall_finish turn it into one. */
			SyscallFault = 1;

			if (!alloc)
				return 0;
		}
		else if (!MemFault) {
			MemFault = 1;
			MemFaultVa = va;
		}

		if (!alloc)
			return 0;
		/* fall through and allocate: the instruction is abandoned anyway,
		 * and this keeps the accessors total (no NULL deref below) */
	}

	if (!l2) {
		if (!alloc)
			return 0;

		l2 = xcalloc(1u << L2BITS, sizeof *l2);
		L1[i1] = l2;
	}

	if (!l2[i2]) {
		if (!alloc)
			return 0;

		l2[i2] = xcalloc(PGSZ, 1);
	}

	return l2[i2];
}

void fault(uint32_t va, const char *what);

/* ---- SVR2 shared-memory attachments ------------------------------------ *
 * An attached segment's guest pages POINT INTO a host SysV segment (host
 * shmat): the page-table entries for the attach range are set to host
 * addresses inside that mapping, so every guest process attached to the
 * same id reads and writes the same physical bytes -- and a real host
 * fork() inherits the attachment SHARED, exactly as SVR2 fork does, while
 * ordinary (calloc'd) guest memory stays private.  The bookkeeping exists
 * so these foreign pointers are never free()d, and so exec detaches them.
 */

struct shmatt Shmatt[SHMATT_MAX];
uint32_t Shm_next = 0x50000000u; /* kernel-chosen attach addresses */

int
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
 * private page frees that page.
 */

void
set_page(uint32_t va, unsigned char *p)
{
	uint32_t i1 = va >> (PGBITS + L2BITS);
	uint32_t i2 = (va >> PGBITS) & ((1u << L2BITS) - 1);
	unsigned char **l2 = L1[i1];

	if (!l2) {
		if (!p)
			return;

		l2 = xcalloc(1u << L2BITS, sizeof *l2);
		L1[i1] = l2;
	}

	if (p && l2[i2] && shm_att_of(va) < 0)
		free(l2[i2]);

	l2[i2] = p;
}

/* free every allocated guest page (used by exec to start a fresh image) */

void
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

	for (k = 0; k < SHMATT_MAX; k++) { /* exec detaches every attachment */
		if (Shmatt[k].host) {
			shmdt(Shmatt[k].host);
			Shmatt[k].host = 0;
		}
	}

}

/* Discard the private guest pages in [va, va+len) so the range reads back as
 * zero (unmapped) and a later store re-allocates a fresh page.  Foreign
 * (shm-attached) pages are left in place -- their memory belongs to the host
 * segment.  Used by mmap/munmap to keep anonymous mappings sparse: a fresh
 * MAP_ANON needs no allocation at all (unmapped reads already return 0), a
 * remap (MAP_FIXED, or an rtld bss overlay) discards whatever was there, and
 * munmap actually releases the pages instead of leaking them.  va/len are
 * assumed page-granular (mmap rounds them); a page count avoids address wrap.
 */
void
clear_pages(uint32_t va, uint32_t len)
{
	uint32_t npg = (len + PGMASK) >> PGBITS;
	uint32_t a = va & ~PGMASK;
	uint32_t k;

	for (k = 0; k < npg; k++, a += PGSZ) {
		uint32_t i1 = a >> (PGBITS + L2BITS);
		uint32_t i2 = (a >> PGBITS) & ((1u << L2BITS) - 1);
		unsigned char **l2 = L1[i1];

		if (l2 && l2[i2] && shm_att_of(a) < 0) {
			free(l2[i2]);
			l2[i2] = 0; /* now reads as zero; a store re-allocates */
		}
	}
}

unsigned char
rb(uint32_t va)
{
	unsigned char *p = pageptr(va, 0);

	/* an unmapped page reads as zero: bss and fresh stack are
	 * zero-filled memory in a real address space, and the guest never
	 * sees a fault for touching them.  (Writes allocate on demand.)
	 */

	if (!p)
		return 0;

	return p[va & PGMASK];
}

uint32_t g_watch; /* APSIM_WATCH: report writes into [g_watch,g_watch+4) */
uint32_t g_pc;	  /* current instruction PC, for watchpoint reporting */

/* APSIM_OPCOV: opcode-execution coverage.  When APSIM_OPCOV names a file, exec
 * marks each dispatched opcode (0x000-0x0ff base, 0x100-0x1ff ESCD G/H/vector,
 * 0x200-0x2ff ESCF) and opcov_dump() appends the hit set at exit; tests/opcov.sh
 * runs the suite this way and reports which of the emulated opcodes are covered.
 */
unsigned char OpcovHit[0x300];
const char *OpcovPath;

void
opcov_dump(void)
{
	FILE *f;
	int i;

	if (!OpcovPath || !(f = fopen(OpcovPath, "a")))
		return;

	for (i = 0; i < 0x300; i++)
		if (OpcovHit[i])
			fprintf(f, "%03x\n", i);

	fclose(f);
}

void
wb(uint32_t va, unsigned char v)
{
	unsigned char *p = pageptr(va, 1);

	if (g_watch && va >= g_watch && va < g_watch + 4)
		fprintf(stderr, "[watch %08x <- %02x @pc=%08x  (was %02x)]\n", va, v, g_pc, p[va & PGMASK]);

	p[va & PGMASK] = v;
}

/* Scalar 16-/32-bit accessors.  Most operands sit wholly within one page, so
 * resolve the page once and assemble the little-endian value from that single
 * pointer instead of translating each byte (finding: ~20-25% on memory
 * operands).  The byte assembly is bit-identical to the per-byte path and stays
 * host-endian-independent; only when the value straddles a page boundary do we
 * fall back to rb()/wb().  Stores keep the watchpoint on the byte path.
 */

uint32_t
r32(uint32_t va)
{
	uint32_t off = va & PGMASK;

	if (off <= PGSZ - 4) { /* wholly on one page */
		unsigned char *p = pageptr(va, 0);

		if (!p)
			return 0; /* unmapped reads as zero */

		p += off;
		return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
	}

	return rb(va) | (rb(va + 1) << 8) | (rb(va + 2) << 16) | ((uint32_t)rb(va + 3) << 24);
}

uint16_t
r16(uint32_t va)
{
	uint32_t off = va & PGMASK;

	if (off <= PGSZ - 2) {
		unsigned char *p = pageptr(va, 0);

		if (!p)
			return 0;

		p += off;
		return (uint16_t)(p[0] | (p[1] << 8));
	}

	return (uint16_t)(rb(va) | (rb(va + 1) << 8));
}

/* true if the 4-byte watchpoint window overlaps [va, va+len) */
static int
watch_hit(uint32_t va, uint32_t len)
{
	return g_watch && va < g_watch + 4 && g_watch < va + len;
}

void
w32(uint32_t va, uint32_t v)
{
	uint32_t off = va & PGMASK;

	if (off <= PGSZ - 4 && !watch_hit(va, 4)) {
		unsigned char *p = pageptr(va, 1); /* writes allocate */

		p += off;
		p[0] = (unsigned char)v;
		p[1] = (unsigned char)(v >> 8);
		p[2] = (unsigned char)(v >> 16);
		p[3] = (unsigned char)(v >> 24);
		return;
	}

	wb(va, v);
	wb(va + 1, v >> 8);
	wb(va + 2, v >> 16);
	wb(va + 3, v >> 24);
}

void
w16(uint32_t va, uint16_t v)
{
	uint32_t off = va & PGMASK;

	if (off <= PGSZ - 2 && !watch_hit(va, 2)) {
		unsigned char *p = pageptr(va, 1);

		p += off;
		p[0] = (unsigned char)v;
		p[1] = (unsigned char)(v >> 8);
		return;
	}

	wb(va, v);
	wb(va + 1, v >> 8);
}

/* copy between host and guest.  Resolve one page per fragment and memcpy the
 * min(n, page-remainder) bytes, instead of a page-table walk per byte (finding:
 * ~15-18x on bulk transfer -- I/O, ELF/mmap population, ptrace bulk, struct
 * translation).  Foreign (shm-attached) pages are contiguous host memory and
 * copy the same way.  Unmapped read fragments are zeroed; write fragments that
 * overlap the watchpoint fall back to the byte path so each store is reported.
 */

void
guest_read(uint32_t va, void *dst, size_t n)
{
	unsigned char *d = dst;

	while (n) {
		uint32_t off = va & PGMASK;
		size_t chunk = PGSZ - off;
		unsigned char *p;

		if (chunk > n)
			chunk = n;

		p = pageptr(va, 0);

		if (p)
			memcpy(d, p + off, chunk);
		else
			memset(d, 0, chunk); /* unmapped reads as zero */

		d += chunk;
		va += chunk;
		n -= chunk;
	}
}

void
guest_write(uint32_t va, const void *src, size_t n)
{
	const unsigned char *s = src;

	while (n) {
		uint32_t off = va & PGMASK;
		size_t chunk = PGSZ - off;

		if (chunk > n)
			chunk = n;

		if (watch_hit(va, (uint32_t)chunk)) {
			size_t k; /* bytewise so each watched store is reported */

			for (k = 0; k < chunk; k++)
				wb(va + (uint32_t)k, s[k]);
		}
		else {
			unsigned char *p = pageptr(va, 1); /* writes allocate */

			memcpy(p + off, s, chunk);
		}

		s += chunk;
		va += chunk;
		n -= chunk;
	}
}

/* ---- CPU state --------------------------------------------------------- *
 * Per-LWP execution context is thread-local: one host thread runs each guest
 * LWP (see the GIL section below), so R[]/CC and the signal-delivery state
 * live in _Thread_local storage instead of being swapped through a save area.
 */

_Thread_local uint32_t R[16]; /* r0..r11, ap=12, fp=13, sp=14, pc=15 (indices in apsim.h) */

_Thread_local int CC_N, CC_Z, CC_V, CC_C; /* condition codes */
_Thread_local uint32_t PswTrap;		  /* PSW_T/IV/FU/DV trap enables */
_Thread_local uint32_t PswTP;		  /* PSL<TP>: trace fault pending */

int Trace, TraceSys, Dbg;

/* APSIM_TRACEDIR: redirect the -s/-t trace to <dir>/trace.<pid> so a forked
 * guest tree yields one file per process instead of interleaving on stderr.
 */

void
trace_reopen(void)
{
	char *d = getenv("APSIM_TRACEDIR"), path[512];

	if (!d || !(Trace || TraceSys))
		return;

	snprintf(path, sizeof path, "%s/trace.%d", d, (int)getpid());
	if (freopen(path, "w", stderr) == NULL)
		return; /* keep the existing stderr if the reopen fails */
	setvbuf(stderr, 0, _IOLBF, 0);
}

const char *Progname;

/* operand-signature model (constants, Optab, initoptab w/ the mnegw fix,
 * tybytes) is the shared generic VAX-11 layer -- see vaxisa/vaxisa.h.
 */

#include "vaxisa.h"
#include "vaxfp.h" /* bit-exact VAX F/D softfloat (the arithmetic core below) */

/* ---- traps ------------------------------------------------------------- */
/* recent-PC ring for post-mortem diagnostics, dumped by die() */

uint32_t g_pcring[PCRING_N];
int g_pcri; /* next slot to write */
int g_pcn;  /* entries recorded so far (saturates at PCRING_N) */

static void
pcring_dump(void)
{
	int k, cnt = g_pcn, first = (g_pcn < PCRING_N) ? 0 : g_pcri;

	if (cnt == 0)
		return; /* nothing executed yet */

	fprintf(stderr, "apsim: recent PCs (oldest..newest):");

	for (k = 0; k < cnt; k++)
		fprintf(stderr, " %08x", g_pcring[(first + k) % PCRING_N]);

	fprintf(stderr, "\n");
}

#include <stdarg.h>

_Noreturn void
die(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fprintf(stderr, "apsim: ");
	vfprintf(stderr, fmt, ap);
	fprintf(stderr, "\n");
	va_end(ap);
	pcring_dump();
	exit(2);
}

/* ---- checked allocation for emulator-internal state ---------------------- *
 * These back the emulator's OWN bookkeeping (page tables, opcode metadata,
 * directory snapshots) -- allocations whose size the guest does not control
 * and whose failure is not recoverable.  They die() rather than return NULL,
 * so a caller uses the result unconditionally (no NULL deref, no realloc
 * leak-on-failure).  Guest-driven syscall buffers must NOT use these: those
 * are bounded (GIOMAX) and return ENOMEM to the guest instead.
 */
void *
xmalloc(size_t n)
{
	void *p = malloc(n ? n : 1);

	if (!p)
		die("out of memory (malloc %zu)", n);

	return p;
}

void *
xcalloc(size_t nmemb, size_t size)
{
	void *p;

	if (size && nmemb > SIZE_MAX / size)
		die("allocation overflow (calloc %zu x %zu)", nmemb, size);

	p = calloc(nmemb ? nmemb : 1, size ? size : 1);

	if (!p)
		die("out of memory (calloc %zu x %zu)", nmemb, size);

	return p;
}

void *
xrealloc(void *old, size_t n)
{
	void *p = realloc(old, n ? n : 1);

	if (!p)
		die("out of memory (realloc %zu)", n);

	return p;
}

void
fault(uint32_t va, const char *what)
{
	die("%s fault at 0x%08x (pc=0x%08x)", what, va, R[PC]);
}

/* ---- operand decode ---------------------------------------------------- *
 * Each operand is resolved to a descriptor: either a register (regnum>=0)
 * or a memory address.  For read/modify operands the value is loaded now;
 * for write/modify we keep where to store; for address/branch we keep the
 * effective address / target.  Auto-increment/decrement side effects are
 * applied as the specifier is decoded, exactly as the CPU does.
 */

struct opnd {
	int isreg; /* value/target is a register (regnum), else memory (addr) */
	int reg;
	uint32_t addr;
	uint32_t val;	     /* loaded value (read/modify), low 32 bits for Q/D */
	uint32_t val2;	     /* high 32 bits for TYPQ/TYPD */
	uint32_t val3, val4; /* upper 64 bits for TYPH / octaword (16 bytes) */
	int lit;	     /* operand was a short-literal/immediate */
};

/* fp_dispatch is defined far below (with the FP core) but called up in exec();
 * forward-declare it now that struct opnd is complete.  It takes struct opnd *,
 * which is why it lives here rather than in apsim.h -- that header deliberately
 * does not pull in the ISA/FP tables.
 */

int fp_dispatch(int op, struct opnd *ops, int type);

static uint32_t
loadn(uint32_t a, int nb)
{
	return nb == 1 ? (uint32_t)rb(a) : nb == 2 ? (uint32_t)r16(a)
						   : r32(a);
}

static void
storen(uint32_t a, int nb, uint32_t v)
{
	if (nb == 1)
		wb(a, v);
	else if (nb == 2)
		w16(a, v);
	else
		w32(a, v);
}

/* decode one operand specifier at *pc, advancing *pc; access=ACCx, type=TYPx */

/* Set when an operand specifier names a RESERVED addressing mode.  The VAX
 * requires a reserved-addressing-mode fault (SIGILL in Unix) rather than
 * inventing a result; exec() checks this after decoding and aborts the
 * instruction.  Per-thread because each guest LWP decodes on its own host
 * thread.
 *
 * (The fault is raised after the operand walk rather than before any
 * autoincrement/autodecrement side effect: a real VAX would not have applied
 * those.  It only matters to a program that catches SIGILL and resumes, which a
 * reserved mode -- something no assembler emits -- makes vanishingly unlikely.)
 */

static _Thread_local int OpndFault;

/* Set when an instruction must take a mandatory FAULT: the instruction does not
 * complete, its destination is left untouched, and exec() rewinds to it and
 * delivers a signal.  ResOpFault holds that signal (0 = none) and ResOpWhat
 * names the cause for the diagnostic.  Two kinds occur:
 *
 *   SIGILL  reserved OPERAND -- the value is architecturally illegal: a
 *           variable-bit-field size above 32, a POLY degree above 31, a PSW
 *           mask with reserved bits set, or a floating operand in the VAX
 *           reserved encoding (sign=1, exponent=0).
 *   SIGFPE  arithmetic fault -- floating overflow or floating divide-by-zero.
 *           These are faults on the VAX, not traps: nothing is stored.
 *
 * apsim used to clamp, ignore, or saturate in every one of these cases, quietly
 * producing a result the hardware would never have produced.
 */

static _Thread_local int ResOpFault;
static _Thread_local int ResOpCode; /* the fault's guest si_code, a G_ILL/G_FPE below */
static _Thread_local const char *ResOpWhat;

/* GUEST si_code values, from the guest's own sys/siginfo.h.  The VAX names seven
 * arithmetic exceptions (vax/trap.h) and NetBSD carries the distinction all the
 * way out to the handler, so a fault that reports only "SIGFPE" is discarding
 * the half of the information the guest actually branches on.
 *
 * Spelled with a G_ prefix and defined here rather than taken from the host's
 * <signal.h>: these travel into guest memory, so they are part of the emulated
 * ABI and must not silently follow the host's if the two ever diverge.  (Today
 * they agree, which is exactly the kind of coincidence worth pinning down.)
 */
#define G_ILL_ILLOPN 2 /* reserved operand */
#define G_ILL_ILLADR 3 /* reserved addressing mode */
#define G_FPE_INTDIV 1
#define G_FPE_INTOVF 2
#define G_FPE_FLTDIV 3
#define G_FPE_FLTOVF 4
#define G_FPE_FLTUND 5
#define G_FPE_FLTSUB 8 /* INDEX subscript range */
#define G_FPE_FLTINV 7 /* invalid floating operation */
#define G_TRAP_TRACE 2 /* SIGTRAP: single-step, not a breakpoint */
#define G_SEGV_MAPERR 1 /* SIGSEGV: address not mapped */

#define RAISE_INSN_FAULT(sig, code, what) \
	do {                              \
		ResOpWhat = (what);       \
		ResOpCode = (code);       \
		ResOpFault = (sig);       \
	}                                 \
	while (0)

#define RESERVED_OPERAND(what) RAISE_INSN_FAULT(4, ILL_ILLOPN, (what)) /* SIGILL */
#define FP_FAULT(code, what) RAISE_INSN_FAULT(8, (code), (what))       /* SIGFPE */

/* Which instructions mean "integer overflow" when they set V, and which mean
 * "decimal overflow".  Both are TRAPS on the VAX, not faults: the instruction
 * completes and stores its (low-order, truncated) result, and only then, if the
 * matching PSW enable is set, is SIGFPE raised.  That is exactly why the
 * decision is made here -- from the opcode, after the instruction ran -- rather
 * than at each of the fifty-odd arithmetic sites.
 *
 * It has to be keyed on the opcode and not simply on "V came out set", because
 * V is not exclusively an overflow flag: BISPSW and BICPSW write it by
 * definition, RET and REI restore it from a saved PSW, and the decimal
 * instructions set it for decimal overflow, which the *other* enable governs.
 * Trapping on any of those would deliver a signal the hardware never raises.
 *
 * Not listed, deliberately: EMUL (a 64-bit product of two longwords cannot
 * overflow, V is always 0), INDEX (its out-of-range case is the separate
 * subscript trap, already raised at the instruction), the widening converts
 * (cvtbw/cvtbl/cvtwl -- V is always 0), the floating ACBs and all floating
 * arithmetic (their overflow is a fault, taken at the instruction), and
 * MOVP/CMPP (V is 0 or a comparison result, never overflow).
 */

static int
op_int_overflow(int op)
{
	switch (op) {
	case 0x58:				    /* adawi		     */
	case 0x80: case 0x81: case 0xa0: case 0xa1: /* addb2/3 addw2/3	     */
	case 0xc0: case 0xc1:			    /* addl2/3		     */
	case 0x82: case 0x83: case 0xa2: case 0xa3: /* subb2/3 subw2/3	     */
	case 0xc2: case 0xc3:			    /* subl2/3		     */
	case 0x84: case 0x85: case 0xa4: case 0xa5: /* mulb2/3 mulw2/3	     */
	case 0xc4: case 0xc5:			    /* mull2/3		     */
	case 0x86: case 0x87: case 0xa6: case 0xa7: /* divb2/3 divw2/3	     */
	case 0xc6: case 0xc7:			    /* divl2/3		     */
	case 0xd8: case 0xd9:			    /* adwc sbwc	     */
	case 0x96: case 0xb6: case 0xd6:	    /* incb incw incl	     */
	case 0x97: case 0xb7: case 0xd7:	    /* decb decw decl	     */
	case 0x8e: case 0xae: case 0xce:	    /* mnegb mnegw mnegl     */
	case 0x78: case 0x79:			    /* ashl ashq	     */
	case 0x7b:				    /* ediv		     */
	case 0x9d: case 0x3d: case 0xf1:	    /* acbb acbw acbl	     */
	case 0xf2: case 0xf3:			    /* aoblss aobleq	     */
	case 0xf4: case 0xf5:			    /* sobgeq sobgtr	     */
	case 0x33: case 0xf6: case 0xf7:	    /* cvtwb cvtlb cvtlw     */
	case 0x48: case 0x49: case 0x4a: case 0x4b: /* cvtfb/w/l cvtrfl	     */
	case 0x68: case 0x69: case 0x6a: case 0x6b: /* cvtdb/w/l cvtrdl	     */
	case 0x148: case 0x149: case 0x14a: case 0x14b: /* cvtgb/w/l cvtrgl  */
	case 0x168: case 0x169: case 0x16a: case 0x16b: /* cvthb/w/l cvtrhl  */
	case 0x36:				    /* cvtpl		     */
		return 1;
	}

	return 0;
}

static int
op_dec_overflow(int op)
{
	switch (op) {
	case 0x20: case 0x21:	     /* addp4 addp6	   */
	case 0x22: case 0x23:	     /* subp4 subp6	   */
	case 0x25: case 0x27:	     /* mulp divp	   */
	case 0xf9:		     /* cvtlp		   */
	case 0x08: case 0x09:	     /* cvtps cvtsp	   */
	case 0x24: case 0x26:	     /* cvtpt cvttp	   */
	case 0xf8:		     /* ashp		   */
	case 0x38:		     /* editpc		   */
		return 1;
	}

	return 0;
}

/* Undo log for operand-specifier side effects.
 *
 * A VAX FAULT is defined by the property that the instruction can be restarted:
 * "the registers and memory are left in a consistent state such that
 * eliminating the fault condition and restarting the instruction gives correct
 * results".  Autoincrement and autodecrement break that on their own -- an
 * instruction whose second specifier is reserved has already bumped the
 * register named by its first, and restarting it would bump that register
 * twice.  So the increments are logged as they are applied and rolled back if
 * the instruction ends up faulting rather than completing.
 *
 * Only the three modes that write a register during specifier evaluation are
 * logged, so an instruction with none of them costs nothing but the counter
 * reset.  Six operands is the architectural maximum and index mode adds no
 * specifier beyond its base, so the log cannot exceed six entries.
 */

static _Thread_local struct {
	int reg;
	uint32_t old;
} Sfx[8];

static _Thread_local int Nsfx;

static void
sfx_note(int reg)
{
	if (Nsfx < (int)(sizeof Sfx / sizeof Sfx[0])) {
		Sfx[Nsfx].reg = reg;
		Sfx[Nsfx].old = R[reg];
		Nsfx++;
	}
}

static void
sfx_undo(void)
{
	while (Nsfx > 0) {
		Nsfx--;
		R[Sfx[Nsfx].reg] = Sfx[Nsfx].old;
	}
}

static void
decode_opnd(uint32_t *pc, int access, int type, struct opnd *o)
{
	int nb = tybytes(type);
	int spec, mode, reg;

	o->isreg = 0;
	o->reg = -1;
	o->addr = 0;
	o->val = 0;
	o->val2 = 0;
	o->val3 = 0;
	o->val4 = 0;
	o->lit = 0;

	if (access == ACCB) { /* branch displacement, no specifier byte */
		int32_t d;

		if (nb == 1)
			d = (int8_t)rb(*pc), *pc += 1;
		else
			d = (int16_t)r16(*pc), *pc += 2;

		o->addr = *pc + d; /* target (pc already past displacement) */
		return;
	}

	spec = rb((*pc)++);
	mode = (spec >> 4) & 0xf;
	reg = spec & 0xf;

	if (mode < 4) { /* short literal 0..63 */
		/* A short literal is read-only: there is nothing to write into and
		 * no address to take, so write, modify and address access are
		 * reserved -- and so is a variable-bit-field BASE, which is the
		 * distinguishing rule of the field access type.  A field is a place,
		 * not a value: `extv $0,$8,$5,r0' has nowhere to take eight bits
		 * from.  No assembler emits it, but the mode is encodable, so the
		 * hardware defines it as reserved rather than as something. */
		if ((access & (ACCW | ACCV)) || (access & ACCESSMASK) == ACCA) {
			OpndFault = 1;
			return;
		}

		o->lit = 1;
		o->val = spec;
		o->val2 = 0;

		if (type == TYPF || type == TYPD || type == TYPG || type == TYPH) {
			/* 6-bit float short literal -> the bit pattern for the
			 * operand's type.  The literal is exp<5:3>:frac<2:0>,
			 * denoting the positive value (1 + frac/8) * 2^(exp - 1).
			 * Every VAX float format keeps the sign/exponent/high-
			 * fraction in the first longword and leaves the rest of the
			 * fraction zero, so only that first longword differs by type
			 * (exponent width and bias, and where the 3 fraction bits
			 * land); val2..val4 stay 0.  Layouts match vaxfp.h's
			 * vfp_unpack_f/_d/_g and hfp_unpack.
			 */
			int frac = spec & 7, exp = (spec >> 3) & 7;

			if (type == TYPG) /* 11-bit exp, bias 1024; frac at <3:1> */
				o->val = ((uint32_t)(exp + 1024) << 4) | ((uint32_t)frac << 1);
			else if (type == TYPH) /* 15-bit exp, bias 16384; frac in word1 <15:13> */
				o->val = (uint32_t)(exp + 16384) | ((uint32_t)frac << 29);
			else /* F, D: 8-bit exp, bias 128; frac at <6:4> */
				o->val = ((uint32_t)(exp + 128) << 7) | ((uint32_t)frac << 4);

			o->val2 = 0;
		}

		return;
	}

	if (mode == 4) { /* indexed: [Rx] then base specifier follows */
		int ireg = reg;
		struct opnd base;
		int bmode = (rb(*pc) >> 4) & 0xf; /* peek at the base specifier */

		/* PC may not be the index register, and the base may not itself be
		 * literal, index, or register mode (there is no address to index). */
		if (ireg == PC || bmode <= 5) {
			OpndFault = 1;
			return;
		}

		/* Decode the base for its ADDRESS ONLY (ACCA), never its value: the
		 * effective address is base + index*size, and only that final address
		 * is read.  Passing the real access class here made the recursive call
		 * load from the UN-indexed base as well -- a memory reference the
		 * instruction never makes.  It was invisible while every address read
		 * as zero, but it is a read of whatever the base alone points at, and
		 * `(rN)[rM]` with a negative base and the pointer in the index is
		 * exactly how a compiler emits a displaced array reference. */
		decode_opnd(pc, ACCA, type, &base);
		/* index scales by operand size; only meaningful for memory bases */
		base.addr += R[ireg] * nb;
		*o = base;

		if (!o->isreg) {
			if (access & ACCR) { /* ACCR, ACCM, or a field base (ACCR|ACCV) */
				o->val = loadn(o->addr, nb);

				if (nb >= 8)
					o->val2 = r32(o->addr + 4);

				if (nb >= 16) {
					o->val3 = r32(o->addr + 8);
					o->val4 = r32(o->addr + 12);
				}
			}
		}

		return;
	}

	switch (mode) {

	case 5: /* Rn */
		if ((access & ACCESSMASK) == ACCA) { /* a register has no memory address */
			OpndFault = 1;
			return;
		}

		o->isreg = 1;
		o->reg = reg;

		if (access & ACCR) { /* ACCR, ACCM, or a field base (ACCR|ACCV) */
			o->val = R[reg];

			if (nb >= 8)
				o->val2 = R[(reg + 1) & 15];

			if (nb >= 16) {
				o->val3 = R[(reg + 2) & 15];
				o->val4 = R[(reg + 3) & 15];
			}
		}

		return;

	case 6: /* (Rn) */
		o->addr = R[reg];
		break;

	case 7: /* -(Rn) */
		sfx_note(reg);
		R[reg] -= nb;
		o->addr = R[reg];
		break;

	case 8:			 /* (Rn)+  or  immediate if reg==PC */
		if (reg == PC) { /* #immediate: nb bytes follow */
			o->lit = 1;
			o->addr = *pc;
			o->val = loadn(*pc, nb < 8 ? nb : 4);

			if (nb >= 8)
				o->val2 = r32(*pc + 4);

			if (nb >= 16) {
				o->val3 = r32(*pc + 8);
				o->val4 = r32(*pc + 12);
			}

			*pc += nb;
			return;
		}

		sfx_note(reg);
		o->addr = R[reg];
		R[reg] += nb;
		break;

	case 9: /* *(Rn)+  or  *#absolute if reg==PC */
		if (reg == PC) {
			o->addr = r32(*pc);
			*pc += 4;
		}
		else {
			sfx_note(reg);
			o->addr = r32(R[reg]);
			R[reg] += 4;
		}

		break;

	case 10:
	case 11: /* byte displacement (deferred if 11) */
	case 12:
	case 13: /* word displacement (deferred if 13) */
	case 14:
	case 15: { /* long displacement (deferred if 15) */
		int dn = (mode >> 1) == 5 ? 1 : (mode >> 1) == 6 ? 2
								 : 4;
		int32_t d;
		uint32_t ea;

		if (dn == 1)
			d = (int8_t)rb(*pc), *pc += 1;
		else if (dn == 2)
			d = (int16_t)r16(*pc), *pc += 2;
		else
			d = (int32_t)r32(*pc), *pc += 4;

		ea = (reg == PC ? *pc : R[reg]) + d;

		if (mode & 1)
			ea = r32(ea); /* deferred: one more indirection */

		o->addr = ea;
		break;
	}

	default:
		die("bad addressing mode %d (pc=0x%08x)", mode, R[PC]);
	}

	if (access & ACCR) { /* ACCR, ACCM, or a field base (ACCR|ACCV) */
		o->val = loadn(o->addr, nb < 8 ? nb : 4);

		if (nb >= 8) /* D/G/Q: second longword */
			o->val2 = r32(o->addr + 4);

		if (nb == 16) { /* H_floating / octaword: the upper two longwords too --
				 * without these an H memory read operand was truncated
				 * to its low longword (register/immediate/indexed paths
				 * already load all four).
				 */
			o->val3 = r32(o->addr + 8);
			o->val4 = r32(o->addr + 12);
		}
	}
}

/* store a result back to a write/modify operand */

static void
store_opnd(struct opnd *o, int type, uint32_t v)
{
	int nb = tybytes(type);

	if (o->isreg) {
		if (nb == 1)
			R[o->reg] = (R[o->reg] & ~0xffu) | (v & 0xff);
		else if (nb == 2)
			R[o->reg] = (R[o->reg] & ~0xffffu) | (v & 0xffff);
		else
			R[o->reg] = v;
	}
	else
		storen(o->addr, nb, v);
}

static void
store_opnd_q(struct opnd *o, uint32_t lo, uint32_t hi)
{
	if (o->isreg) {
		R[o->reg] = lo;
		R[(o->reg + 1) & 15] = hi;
	}
	else {
		w32(o->addr, lo);
		w32(o->addr + 4, hi);
	}
}

/* store an octaword / H_floating result (16 bytes = 4 longwords) */

static void
store_opnd_o(struct opnd *o, uint32_t v0, uint32_t v1, uint32_t v2, uint32_t v3)
{
	if (o->isreg) {
		R[o->reg] = v0;
		R[(o->reg + 1) & 15] = v1;
		R[(o->reg + 2) & 15] = v2;
		R[(o->reg + 3) & 15] = v3;
	}
	else {
		w32(o->addr, v0);
		w32(o->addr + 4, v1);
		w32(o->addr + 8, v2);
		w32(o->addr + 12, v3);
	}
}

/* sign-extend a loaded operand value of the given type to 32 bits */

static int32_t
sext(uint32_t v, int type)
{
	if (type == TYPB)
		return (int8_t)v;

	if (type == TYPW)
		return (int16_t)v;

	return (int32_t)v;
}

/* Assemble a signed 64-bit quadword from its two guest longwords.  Done in
 * UNSIGNED then bit-pattern-converted to signed: a signed left shift into the
 * sign bit (`(int64_t)hi << 32` when hi's top bit is set) is undefined even
 * under -fwrapv, whereas the unsigned shift is defined and the uint64->int64
 * conversion is the two's-complement value the VAX quadword denotes. */

static int64_t
sq64(uint32_t hi, uint32_t lo)
{
	return (int64_t)(((uint64_t)hi << 32) | lo);
}

/* clang-format off -- hand-laid instruction/FP/vector dispatch; keep clang-format from rewrapping it. */
/*
 * The instruction execution core.
 *
 * Each instruction: look up its operand signature in Optab (built from
 * as/instrs), decode every operand generically (loading read/modify
 * values, remembering write/modify targets, computing branch targets),
 * then a switch on the opcode implements the operation and stores results.
 */

/* condition-code helpers for the common 2/3-operand integer results */

static void
cc_logical(uint32_t r, int type)
{
	CC_N = (sext(r, type) < 0);
	CC_Z = (maskby(r, type) == 0);
	CC_V = 0;
}

/* branch if cond; disp target already in ops[last].addr for ACCB operand */
#define BRANCH(cond, tgt)              \
	do {                           \
		if (cond)              \
			R[PC] = (tgt); \
	}                              \
	while (0)

/* VAX variable-bit-field base: if the base operand is a register, the field
 * lives in that register (spilling into reg+1 for positions >=32); otherwise
 * it is in memory at the operand's address.  These instructions were the
 * first non-obvious emulation bug: "bbc $1,r2" tests a bit INSIDE r2, but a
 * naive memory-only reading dereferenced a garbage address and never
 * terminated stdio's buffer-drain loop.
 */

static int
field_bit(struct opnd *o, uint32_t pos)
{
	if (o->isreg)
		return (R[(o->reg + (pos >> 5)) & 15] >> (pos & 31)) & 1;

	return (rb(o->addr + (pos >> 3)) >> (pos & 7)) & 1;
}

static void
field_setbit(struct opnd *o, uint32_t pos, int v)
{
	if (o->isreg) {
		int rn = (o->reg + (pos >> 5)) & 15;
		uint32_t m = 1u << (pos & 31);

		R[rn] = v ? R[rn] | m : R[rn] & ~m;
		return;
	}

	uint32_t ba = o->addr + (pos >> 3);
	unsigned char m = 1 << (pos & 7), c = rb(ba);
	wb(ba, v ? c | m : c & ~m);
}

static uint32_t
field_extract(struct opnd *o, int32_t pos, int size)
{
	uint32_t v = 0;
	int k;

	for (k = 0; k < size; k++)
		v |= (uint32_t)field_bit(o, (uint32_t)(pos + k)) << k;

	return v;
}

void
exec(void)
{
	struct opnd ops[6];

	for (;;) {
		if (--PreemptCtr <= 0) { /* preemption point: hand the GIL
					  * to a waiting sibling LWP so CPU-bound threads share.
					  * Always a small slice so a freshly created 2nd LWP starts
					  * getting turns within one slice; gil_yield is a no-op when
					  * nobody is waiting, so single-LWP pays only the counter.
					  */
			PreemptCtr = PREEMPT_SLICE;

			if (Nlwp > 1)
				gil_yield();
		}

		if (R[PC] == SIG_RET_MAGIC) /* handler returned (sentinel) */
			do_sigreturn(SigDepth > 0 ? SigSave[SigDepth - 1].scp : 0);

		/* PSL<T>/PSL<TP>: the architecture's own single-step, and the reason
		 * the PSW carries two bits for it.  At the start of every instruction
		 * a pending trace fault is taken first, and only then is TP reloaded
		 * from T.  That one-instruction lag is the whole point: it lets the
		 * instruction that SETS T -- and, more to the point, the REI or
		 * sigreturn that restores a PSL with T already set -- run to
		 * completion instead of trapping on itself.  The raise must happen
		 * before deliver_signals below, so the fault reaches the handler with
		 * PC still on the instruction about to execute.
		 *
		 * Distinct from TraceStep at the bottom of the loop, which is the
		 * debugger side of the same idea: that one is armed by the TRACER via
		 * PT_STEP, this one by the traced program's own PSW.
		 */
		if (PswTP) {
			PswTP = 0;
			raise_trap_code(5, G_TRAP_TRACE); /* SIGTRAP */
		}

		PswTP = (PswTrap & PSW_T) ? 1 : 0;

		if (SigRaised)
			deliver_signals(); /* sendsig() between instructions */

		/* Clear here rather than at do_syscall's tail: that function has a
		 * dozen early returns (exec into a new image, the fork child, the
		 * restart paths), and leaving the flag set would silently disable
		 * memory checking for the rest of the process's life. */
		InSyscall = 0;

		uint32_t opc_pc = R[PC];
		g_pcring[g_pcri] = opc_pc;
		g_pcri = (g_pcri + 1) % PCRING_N;

		if (g_pcn < PCRING_N)
			g_pcn++;

		int op = rb(R[PC]++);
		struct opdef *od;
		int i, type = TYPL, na;

		if (op == 0xfd) { /* ESCD: G_floating / H_floating 2-byte opcodes */
			op = 0x100 | rb(R[PC]++);
		}
		else if (op == 0xff) { /* ESCF: bugw (FF FE) / bugl (FF FD) */
			op = 0x200 | rb(R[PC]++);
		}
		else if (op == 0xfe) {
			if (raise_fault(4)) {
				R[PC] = opc_pc;
				continue;
			} /* -> SIGILL */

			die("escape opcode 0x%02x unimplemented (pc=0x%08x)", op, opc_pc);
		}

		od = &Optab[op];

		if (!od->seen) {
			if (raise_fault(4)) {
				R[PC] = opc_pc;
				continue;
			} /* -> SIGILL */

			die("unknown opcode 0x%03x (pc=0x%08x)", op, opc_pc);
		}

		na = od->nargs;

		if (OpcovPath)
			OpcovHit[op] = 1; /* APSIM_OPCOV: record this opcode executed */

		if (Trace) {
			fprintf(stderr, "%08x: %-8s %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x sp=%08x\n",
				opc_pc, od->name, R[0], R[1], R[2], R[3], R[4], R[5], R[6], R[7], R[8], R[9], R[10], R[11], R[SP]);
		}

		if (g_watch)
			g_pc = opc_pc; /* for the APSIM_WATCH write watchpoint */

		/* decode all operands per the table signature */
		Nsfx = 0; /* nothing to roll back yet for this instruction */

		for (i = 0; i < na; i++) {
			int at = od->argt[i], access = at & ACCESSMASK, t = at & TYPMASK;

			decode_opnd(&R[PC], access, t, &ops[i]);

			if (i == 0)
				type = t; /* the dominant data type of the op */
		}

		if (OpndFault) { /* reserved addressing mode: the instruction does not
				  * execute -- rewind to it and take the fault */
			OpndFault = 0;
			sfx_undo(); /* ...including the autoincrements already applied
				     * by the specifiers to the left of the bad one */
			R[PC] = opc_pc;

			if (raise_trap_code(4, G_ILL_ILLADR))
				continue; /* -> SIGILL (default action terminates) */

			die("reserved addressing mode in %s, and SIGILL is ignored/blocked (pc=0x%08x)",
			    od->name, opc_pc);
		}

		if (MemFault) { /* a SPECIFIER named an address that does not exist.
				 * Taken here, before the instruction body runs: a
				 * memory-management fault is a fault, so the
				 * instruction must not execute at all and must be
				 * restartable.  Letting it run first -- which is
				 * what apsim used to do, checking only after the
				 * body -- meant it computed on a garbage operand
				 * and could store a result through a destination
				 * that WAS valid, before the signal was reported.
				 * The same check after the body catches a faulting
				 * STORE, where the instruction really did run.
				 */
			MemFault = 0;
			sfx_undo();
			R[PC] = opc_pc;

			if (raise_trap_code(11, G_SEGV_MAPERR))
				continue; /* -> SIGSEGV (default action terminates) */

			die("memory fault at 0x%08x reading an operand of %s, and SIGSEGV is ignored/blocked (pc=0x%08x)",
			    MemFaultVa, od->name, opc_pc);
		}

		switch (op) {

		/* ---- no-ops / control ---- */
		case 0x01:
			break; /* nop */

		case 0x00:     /* halt: privileged in user mode -> reserved-instruction fault */
			if (raise_fault(4)) {
				R[PC] = opc_pc;
				break;
			} /* -> SIGILL */

			die("halt (pc=0x%08x)", opc_pc);

		case 0x2fd: /* bugl (FF FD) -- always a reserved-instruction fault */
		case 0x2fe: /* bugw (FF FE) -- always a reserved-instruction fault */
			if (raise_fault(4)) {
				R[PC] = opc_pc;
				break;
			} /* -> SIGILL */

			die("bugcheck (reserved instruction fault) 0x%03x (pc=0x%08x)", op, opc_pc);

		case 0x03: /* bpt -- breakpoint trap; deliver SIGTRAP to a guest handler
			    * (adb/sdb breakpoints), else stop.  Trap semantics: R[PC]
			    * already points past the bpt, so resume there.
			    */

			if (raise_fault(5))
				break; /* -> SIGTRAP */

			die("breakpoint trap (SIGTRAP), no handler, at pc=0x%08x", opc_pc);

		case 0x02: { /* rei -- return from exception/interrupt.  LEGAL in user
			      * mode: pops new PC and PSL from the stack (the CPU checks the
			      * new PSL cannot raise privilege).  NetBSD/vax libc uses it in
			      * its context-restore paths, so model the user-visible effect:
			      * take the PC and the condition codes from the popped PSL.
			      */
			uint32_t npc = r32(R[SP]), npsl = r32(R[SP] + 4);
			R[SP] += 8;
			R[PC] = npc;
			CC_C = npsl & 1;
			CC_V = (npsl >> 1) & 1;
			CC_Z = (npsl >> 2) & 1;
			CC_N = (npsl >> 3) & 1;
			PswTrap = npsl & PSW_TRAPS; /* including T: this is how a
						     * debugger's resume-with-trace
						     * arrives, and PSL<TP> picks it
						     * up at the next instruction
						     * rather than this one */
			break;
		}

		/* Privileged / system-context instructions.  In user mode apsim
		 * models these as taking a fault (reserved-to-privileged, or needing
		 * PSL/PCB/SCB/MMU state a user-mode simulator does not maintain); they
		 * never appear in a user program.  Recognized here only so the
		 * diagnostic names the instruction rather than "unimplemented opcode".
		 */

		case 0x06: /* ldpctx -- load process context (PCB) */
		case 0x07: /* svpctx -- save process context (PCB) */
		case 0x0c: /* prober -- probe read accessibility */
		case 0x0d: /* probew -- probe write accessibility */
		case 0xda: /* mtpr   -- move to processor register */
		case 0xdb: /* mfpr   -- move from processor register */
		case 0xfc: /* xfc    -- extended function call (implementation-reserved) */
			if (raise_fault(4)) {
				R[PC] = opc_pc;
				break;
			} /* -> SIGILL */

			die("privileged/system instruction '%s' faults in user mode (pc=0x%08x)",
			    od->name, opc_pc);

		case 0xbd: /* chme -- change mode to executive */
		case 0xbe: /* chms -- change mode to supervisor */
		case 0xbf: /* chmu -- change mode to user */
			if (raise_fault(4)) {
				R[PC] = opc_pc;
				break;
			} /* -> SIGILL */

			die("change-mode '%s' unsupported: apsim models only chmk (user<->kernel syscalls) (pc=0x%08x)",
			    od->name, opc_pc);

		/* ---- MOV ---- */
		case 0x90:
		case 0xb0:
		case 0xd0: { /* movb/movw/movl */
			uint32_t v = ops[0].val;

			store_opnd(&ops[1], type, v);
			cc_logical(v, type);
			break;
		}

		case 0x7d: { /* movq */
			store_opnd_q(&ops[1], ops[0].val, ops[0].val2);
			CC_N = ((int32_t)ops[0].val2 < 0);
			CC_Z = (ops[0].val == 0 && ops[0].val2 == 0);
			CC_V = 0;
			break;
		}

		/* ---- MOVZ / CVT (zero/sign extend & convert integer) ---- */
		
		case 0x9a: { /* movzbl */
			uint32_t v = ops[0].val & 0xff;

			store_opnd(&ops[1], TYPL, v);
			cc_logical(v, TYPL);
			break;
		}

		case 0x9b: { /* movzbw */
			uint32_t v = ops[0].val & 0xff;

			store_opnd(&ops[1], TYPW, v);
			cc_logical(v, TYPW);
			break;
		}

		case 0x3c: { /* movzwl */
			uint32_t v = ops[0].val & 0xffff;

			store_opnd(&ops[1], TYPL, v);
			cc_logical(v, TYPL);
			break;
		}

		case 0x98: { /* cvtbl */
			int32_t v = (int8_t)ops[0].val;

			store_opnd(&ops[1], TYPL, v);
			setNZ(v);
			CC_V = 0;
			CC_C = 0; /* CVT clears C */
			break;
		}

		case 0x99: { /* cvtbw */
			int32_t v = (int8_t)ops[0].val;

			store_opnd(&ops[1], TYPW, v);
			setNZ((int16_t)v);
			CC_V = 0;
			CC_C = 0; /* CVT clears C */
			break;
		}

		case 0x32: { /* cvtwl  (word->long, sign-extend) */
			int32_t v = (int16_t)ops[0].val;

			store_opnd(&ops[1], TYPL, v);
			setNZ(v);
			CC_V = 0;
			CC_C = 0; /* CVT clears C */
			break;
		}

		case 0xf6: { /* cvtlb */
			int32_t s = (int32_t)ops[0].val;

			store_opnd(&ops[1], TYPB, s & 0xff);
			setNZ((int8_t)s);
			CC_V = ((int8_t)s != s);
			CC_C = 0; /* CVT clears C */
			break;
		}

		case 0xf7: { /* cvtlw */
			int32_t s = (int32_t)ops[0].val;

			store_opnd(&ops[1], TYPW, s & 0xffff);
			setNZ((int16_t)s);
			CC_V = ((int16_t)s != s);
			CC_C = 0; /* CVT clears C */
			break;
		}

		case 0x33: { /* cvtwb  (word->byte, truncate) */
			int32_t s = (int16_t)ops[0].val;

			store_opnd(&ops[1], TYPB, s & 0xff);
			setNZ((int8_t)s);
			CC_V = ((int8_t)s != s);
			CC_C = 0; /* CVT clears C */
			break;
		}

		/* ---- CLR ---- */

		case 0x94:
			store_opnd(&ops[0], TYPB, 0);
			CC_N = 0;
			CC_Z = 1;
			CC_V = 0;
			break; /* clrb */

		case 0xb4:
			store_opnd(&ops[0], TYPW, 0);
			CC_N = 0;
			CC_Z = 1;
			CC_V = 0;
			break; /* clrw */

		case 0xd4:
			store_opnd(&ops[0], TYPL, 0);
			CC_N = 0;
			CC_Z = 1;
			CC_V = 0;
			break; /* clrl */

		case 0x7c:
			store_opnd_q(&ops[0], 0, 0);
			CC_N = 0;
			CC_Z = 1;
			CC_V = 0;
			break; /* clrq */

		/* ---- MOVA / PUSHA ---- */

		case 0x9e:
			store_opnd(&ops[1], TYPL, ops[0].addr);
			cc_logical(ops[0].addr, TYPL);
			break; /* movab */

		case 0x3e:
			store_opnd(&ops[1], TYPL, ops[0].addr);
			cc_logical(ops[0].addr, TYPL);
			break; /* movaw */

		case 0xde:
			store_opnd(&ops[1], TYPL, ops[0].addr);
			cc_logical(ops[0].addr, TYPL);
			break; /* moval/movad */

		case 0x7e:
			store_opnd(&ops[1], TYPL, ops[0].addr);
			cc_logical(ops[0].addr, TYPL);
			break; /* movaq */

		case 0x9f:
			R[SP] -= 4;
			w32(R[SP], ops[0].addr);
			cc_logical(ops[0].addr, TYPL);
			break; /* pushab */

		case 0x3f:
			R[SP] -= 4;
			w32(R[SP], ops[0].addr);
			cc_logical(ops[0].addr, TYPL);
			break; /* pushaw */

		case 0xdf:
			R[SP] -= 4;
			w32(R[SP], ops[0].addr);
			cc_logical(ops[0].addr, TYPL);
			break; /* pushal */

		case 0x7f:
			R[SP] -= 4;
			w32(R[SP], ops[0].addr);
			cc_logical(ops[0].addr, TYPL);
			break; /* pushaq */

		case 0xdd:
			R[SP] -= 4;
			w32(R[SP], ops[0].val);
			cc_logical(ops[0].val, TYPL);
			break; /* pushl */

		/* ---- index + queue (base-ISA integer; used by Pascal/list code) ---- */

		case 0x0a: { /* index subscript,low,high,size,indexin,indexout */
			int32_t sub = (int32_t)ops[0].val, lo = (int32_t)ops[1].val, hi = (int32_t)ops[2].val;
			int32_t sz = (int32_t)ops[3].val, in = (int32_t)ops[4].val, out = (in + sub) * sz;

			store_opnd(&ops[5], TYPL, (uint32_t)out);
			setNZ(out);
			CC_V = 0;
			CC_C = 0; /* INDEX always clears C -- it is not a range flag */

			/* Out of range raises the subscript-range TRAP (SIGFPE, 4.3BSD's
			 * FPE_SUBRNG_TRAP).  A trap, not a fault: the instruction has
			 * already completed and the result above is stored, so the PC is
			 * NOT rewound.  apsim used to report the range failure by setting
			 * C, which no VAX does -- code that branched on C saw nothing and
			 * an out-of-bounds subscript sailed through. */
			if (sub < lo || sub > hi)
				raise_trap_code(8, G_FPE_FLTSUB);

			break;
		}

		case 0x0e: { /* insque entry,pred -- insert entry after pred (flink@0,blink@4) */
			uint32_t e = ops[0].addr, p = ops[1].addr, succ = r32(p);

			w32(e, succ);
			w32(e + 4, p);
			w32(succ + 4, e);
			w32(p, e);
			CC_N = 0;
			CC_Z = (succ == p);
			CC_V = 0;
			CC_C = (succ == p);
			break;
		}

		case 0x0f: { /* remque entry,addr -- unlink entry, return its address */
			uint32_t e = ops[0].addr, succ = r32(e), pred = r32(e + 4);

			w32(pred, succ);
			w32(succ + 4, pred);
			store_opnd(&ops[1], TYPL, e);
			CC_N = 0;
			CC_Z = (succ == pred);
			CC_V = 0;
			CC_C = (e == succ);
			break;
		}

		/* Interlocked SELF-RELATIVE queues: header/entry links are signed
		 * longword byte-displacements relative to the link's own address
		 * (target = self + disp, mod 2^32; empty header.fwd == 0).  The
		 * secondary interlock (header.fwd bit 0) is always free on this
		 * uniprocessor user-mode sim, so C (insert) is always 0.
		 */

		/* The four INTERLOCKED self-relative queue instructions share a set of
		 * preconditions apsim used to skip entirely:
		 *
		 *  - the header, and an inserted entry, must be QUADWORD aligned, and an
		 *    entry may not be the header itself; otherwise a reserved-operand
		 *    fault.  Without the check a misaligned or self-referential queue was
		 *    quietly built and later traversals walked off it.
		 *  - bit 0 of the header's forward link is the SECONDARY INTERLOCK.  If it
		 *    is already set the queue is busy: the instruction does nothing and
		 *    reports C=1, which is what the guest's retry loop tests.  apsim not
		 *    only ignored the bit, it folded it into the self-relative
		 *    displacement -- so a guest that marked its queue busy had every link
		 *    address computed one byte off.
		 *
		 * apsim is a uniprocessor emulator under the GIL, so an instruction is
		 * indivisible and the interlock cannot be contended from another guest
		 * LWP mid-operation; the bit is therefore never left set on exit.  What
		 * matters architecturally is honouring a bit the GUEST set.
		 *
		 * Alignment is checked in two places, not one.  The operands the
		 * instruction was GIVEN are checked first, as any operand would be.
		 * But the architecture also validates the entry it REACHES by
		 * following a link -- the successor for an insert, the entry itself
		 * for a remove -- because the links live in guest memory and a
		 * half-updated or scribbled-on queue produces an address that is not a
		 * queue entry at all.  Without that second check a corrupt link is
		 * simply traversed: the instruction writes back through it, so one bad
		 * link turns into a wild write and the corruption spreads instead of
		 * stopping at a fault.
		 */

		case 0x5c: { /* insqhi entry.ab, header.aq -- insert at head */
			uint32_t E = ops[0].addr, H = ops[1].addr, fwd, first;

			if ((E & 7) || (H & 7) || E == H) {
				RESERVED_OPERAND("interlocked queue entry/header misaligned or aliased");
				break;
			}

			fwd = r32(H);

			if (fwd & 1) { /* queue busy: insert nothing */
				CC_N = CC_Z = CC_V = 0;
				CC_C = 1;
				break;
			}

			first = H + fwd;

			if (first & 7) { /* the queue's own links are corrupt */
				RESERVED_OPERAND("interlocked queue successor misaligned");
				break;
			}

			w32(E, first - E);
			w32(E + 4, H - E);
			w32(first + 4, E - first);
			w32(H, E - H);
			CC_N = 0;
			CC_Z = (fwd == 0); /* the queue was empty; this entry is now the only one */
			CC_V = 0;
			CC_C = 0;
			break;
		}

		case 0x5d: { /* insqti entry.ab, header.aq -- insert at tail */
			uint32_t E = ops[0].addr, H = ops[1].addr, fwd, last;

			if ((E & 7) || (H & 7) || E == H) {
				RESERVED_OPERAND("interlocked queue entry/header misaligned or aliased");
				break;
			}

			fwd = r32(H);

			if (fwd & 1) {
				CC_N = CC_Z = CC_V = 0;
				CC_C = 1;
				break;
			}

			last = H + r32(H + 4);

			if (last & 7) {
				RESERVED_OPERAND("interlocked queue predecessor misaligned");
				break;
			}

			w32(E, H - E);
			w32(E + 4, last - E);
			w32(last, E - last);
			w32(H + 4, E - H);
			CC_N = 0;
			CC_Z = (fwd == 0);
			CC_V = 0;
			CC_C = 0;
			break;
		}

		case 0x5e: { /* remqhi header.aq, addr.wl -- remove from head */
			uint32_t H = ops[0].addr, fwd, E, next;

			if (H & 7) {
				RESERVED_OPERAND("interlocked queue header misaligned");
				break;
			}

			fwd = r32(H);

			if (fwd & 1) { /* queue busy: remove nothing */
				CC_N = CC_Z = CC_V = 0;
				CC_C = 1;
				break;
			}

			if (fwd == 0) { /* empty: V flags "nothing removed" */
				CC_N = 0;
				CC_Z = 1;
				CC_V = 1;
				CC_C = 0;
				break;
			}

			E = H + fwd;

			if (E & 7) {
				RESERVED_OPERAND("interlocked queue entry misaligned");
				break;
			}

			next = E + r32(E);
			w32(H, next - H);
			w32(next + 4, H - next);
			store_opnd(&ops[1], TYPL, E);
			CC_N = 0;
			CC_Z = (r32(H) == 0); /* queue empty after the removal */
			CC_V = 0;
			CC_C = 0;
			break;
		}

		case 0x5f: { /* remqti header.aq, addr.wl -- remove from tail */
			uint32_t H = ops[0].addr, fwd, E, prev;

			if (H & 7) {
				RESERVED_OPERAND("interlocked queue header misaligned");
				break;
			}

			fwd = r32(H);

			if (fwd & 1) {
				CC_N = CC_Z = CC_V = 0;
				CC_C = 1;
				break;
			}

			if (fwd == 0) {
				CC_N = 0;
				CC_Z = 1;
				CC_V = 1;
				CC_C = 0;
				break;
			}

			E = H + r32(H + 4);

			if (E & 7) {
				RESERVED_OPERAND("interlocked queue entry misaligned");
				break;
			}

			prev = E + r32(E + 4);
			w32(H + 4, prev - H);
			w32(prev, H - prev);
			store_opnd(&ops[1], TYPL, E);
			CC_N = 0;
			CC_Z = (r32(H) == 0);
			CC_V = 0;
			CC_C = 0;
			break;
		}

		/* ---- arithmetic: ADD/SUB (2 & 3 operand) ---- */
		case 0x80:
		case 0xa0:
		case 0xc0: { /* addb2/addw2/addl2 */
			int64_t a = sext64(ops[1].val, type), b = sext64(ops[0].val, type), r = a + b;

			store_opnd(&ops[1], type, (uint32_t)r);
			setNZ(sext((uint32_t)r, type));
			CC_V = (sext64((uint32_t)r, type) != r);
			CC_C = ((uint64_t)maskby(a, type) + (uint64_t)maskby(b, type)) >> (8 * tybytes(type));
			break;
		}

		case 0x81:
		case 0xa1:
		case 0xc1: { /* addb3/addw3/addl3 */
			int64_t a = sext64(ops[0].val, type), b = sext64(ops[1].val, type), r = a + b;

			store_opnd(&ops[2], type, (uint32_t)r);
			setNZ(sext((uint32_t)r, type));
			CC_V = (sext64((uint32_t)r, type) != r);
			CC_C = ((uint64_t)maskby(a, type) + (uint64_t)maskby(b, type)) >> (8 * tybytes(type));
			break;
		}

		case 0x82:
		case 0xa2:
		case 0xc2: { /* subb2/subw2/subl2 */
			int64_t a = sext64(ops[1].val, type), b = sext64(ops[0].val, type), r = a - b;

			store_opnd(&ops[1], type, (uint32_t)r);
			setNZ(sext((uint32_t)r, type));
			CC_V = (sext64((uint32_t)r, type) != r);
			CC_C = (maskby(a, type) < maskby(b, type));
			break;
		}

		case 0x83:
		case 0xa3:
		case 0xc3: { /* subb3/subw3/subl3 */
			int64_t a = sext64(ops[1].val, type), b = sext64(ops[0].val, type), r = a - b;

			store_opnd(&ops[2], type, (uint32_t)r);
			setNZ(sext((uint32_t)r, type));
			CC_V = (sext64((uint32_t)r, type) != r);
			CC_C = (maskby(a, type) < maskby(b, type));
			break;
		}

		case 0xd8: { /* adwc: dst = dst + src + C  (longword only) */
			int64_t a = sext64(ops[1].val, TYPL), b = sext64(ops[0].val, TYPL), c = CC_C ? 1 : 0, r = a + b + c;

			store_opnd(&ops[1], TYPL, (uint32_t)r);
			setNZ(sext((uint32_t)r, TYPL));
			CC_V = (sext64((uint32_t)r, TYPL) != r);
			CC_C = ((uint64_t)maskby(a, TYPL) + (uint64_t)maskby(b, TYPL) + (uint64_t)c) >> 32;
			break;
		}

		case 0xd9: { /* sbwc: dst = dst - src - C  (longword only) */
			int64_t a = sext64(ops[1].val, TYPL), b = sext64(ops[0].val, TYPL), c = CC_C ? 1 : 0, r = a - b - c;

			store_opnd(&ops[1], TYPL, (uint32_t)r);
			setNZ(sext((uint32_t)r, TYPL));
			CC_V = (sext64((uint32_t)r, TYPL) != r);
			CC_C = ((uint64_t)maskby(a, TYPL) < (uint64_t)maskby(b, TYPL) + (uint64_t)c);
			break;
		}


		/* ---- MUL/DIV (2 & 3 operand) ---- */

		case 0x84:
		case 0xa4:
		case 0xc4: { /* mulb2/mulw2/mull2 */
			int64_t r = sext64(ops[1].val, type) * sext64(ops[0].val, type);

			store_opnd(&ops[1], type, (uint32_t)r);
			setNZ(sext((uint32_t)r, type));
			CC_V = (sext64((uint32_t)r, type) != r);
			CC_C = 0;
			break;
		}

		case 0x85:
		case 0xa5:
		case 0xc5: { /* mulb3/mulw3/mull3 */
			int64_t r = sext64(ops[0].val, type) * sext64(ops[1].val, type);

			store_opnd(&ops[2], type, (uint32_t)r);
			setNZ(sext((uint32_t)r, type));
			CC_V = (sext64((uint32_t)r, type) != r);
			CC_C = 0;
			break;
		}

		case 0x86:
		case 0xa6:
		case 0xc6: { /* divb2/divw2/divl2 */
			int32_t a = sext(ops[1].val, type), b = sext(ops[0].val, type), r;
			int32_t tmin = type == TYPB ? -128 : type == TYPW ? -32768
									  : (int32_t)0x80000000;

			if (b == 0) {
				if (raise_trap_code(8, G_FPE_INTDIV)) /* handler, else default action */
					break;

				CC_V = 1;
				break;
			} /* divide by zero, and it is ignored/blocked: quotient unpredictable */

			if (b == -1 && a == tmin) { /* type_min / -1: quotient unrepresentable
						     * in the destination -- would trap (SIGFPE) on the
						     * host, so guard it and set overflow like the VAX.
						     * Recognized per data type (byte/word/long), not
						     * just 32-bit INT_MIN, so divb/divw also set V.
						     */
				store_opnd(&ops[1], type, (uint32_t)a);
				setNZ(a);
				CC_V = 1;
				CC_C = 0;
				break;
			}
			r = a / b;
			store_opnd(&ops[1], type, (uint32_t)r);
			setNZ(sext((uint32_t)r, type));
			CC_V = 0;
			CC_C = 0;
			break;
		}

		case 0x87:
		case 0xa7:
		case 0xc7: { /* divb3/divw3/divl3 */
			int32_t a = sext(ops[1].val, type), b = sext(ops[0].val, type), r;
			int32_t tmin = type == TYPB ? -128 : type == TYPW ? -32768
									  : (int32_t)0x80000000;

			if (b == 0) {
				if (raise_trap_code(8, G_FPE_INTDIV)) /* handler, else default action */
					break;

				CC_V = 1;
				break;
			} /* divide by zero, and it is ignored/blocked: quotient unpredictable */

			if (b == -1 && a == tmin) { /* type_min / -1 overflow (per data type) */
				store_opnd(&ops[2], type, (uint32_t)a);
				setNZ(a);
				CC_V = 1;
				CC_C = 0;
				break;
			}

			r = a / b;
			store_opnd(&ops[2], type, (uint32_t)r);
			setNZ(sext((uint32_t)r, type));
			CC_V = 0;
			CC_C = 0;
			break;
		}

		/* ---- BIT logic ---- */
		case 0x88:
		case 0xa8:
		case 0xc8: { /* bisb2/bisw2/bisl2 (OR) */
			uint32_t r = ops[1].val | ops[0].val;

			store_opnd(&ops[1], type, r);
			cc_logical(r, type);
			break;
		}

		case 0x89:
		case 0xa9:
		case 0xc9: { /* bisb3/bisw3/bisl3 */
			uint32_t r = ops[0].val | ops[1].val;

			store_opnd(&ops[2], type, r);
			cc_logical(r, type);
			break;
		}

		case 0x8a:
		case 0xaa:
		case 0xca: { /* bicb2/bicw2/bicl2 (AND NOT) */
			uint32_t r = ops[1].val & ~ops[0].val;

			store_opnd(&ops[1], type, r);
			cc_logical(r, type);
			break;
		}

		case 0x8b:
		case 0xab:
		case 0xcb: { /* bicb3/bicw3/bicl3 */
			uint32_t r = ops[1].val & ~ops[0].val;

			store_opnd(&ops[2], type, r);
			cc_logical(r, type);
			break;
		}

		case 0x8c:
		case 0xac:
		case 0xcc: { /* xorb2/xorw2/xorl2 */
			uint32_t r = ops[1].val ^ ops[0].val;

			store_opnd(&ops[1], type, r);
			cc_logical(r, type);
			break;
		}

		case 0x8d:
		case 0xad:
		case 0xcd: { /* xorb3/xorw3/xorl3 */
			uint32_t r = ops[0].val ^ ops[1].val;

			store_opnd(&ops[2], type, r);
			cc_logical(r, type);
			break;
		}

		case 0x93:
		case 0xb3:
		case 0xd3: { /* bitb/bitw/bitl (test AND) */
			uint32_t r = ops[1].val & ops[0].val;

			cc_logical(r, type);
			break;
		}

		/* ---- INC/DEC ---- */
		
		case 0x96:
		case 0xb6:
		case 0xd6: { /* incb/incw/incl */
			int64_t a = sext64(ops[0].val, type), r = a + 1;

			store_opnd(&ops[0], type, (uint32_t)r);
			setNZ(sext((uint32_t)r, type));
			CC_V = (sext64((uint32_t)r, type) != r);
			CC_C = (maskby((uint32_t)r, type) == 0);
			break;
		}

		case 0x97:
		case 0xb7:
		case 0xd7: { /* decb/decw/decl */
			int64_t a = sext64(ops[0].val, type), r = a - 1;

			store_opnd(&ops[0], type, (uint32_t)r);
			setNZ(sext((uint32_t)r, type));
			CC_V = (sext64((uint32_t)r, type) != r);
			CC_C = (maskby(a, type) == 0);
			break;
		}

		/* ---- TST / CMP / MNEG ---- */

		case 0x95:
		case 0xb5:
		case 0xd5: /* tstb/tstw/tstl */
			setNZ(sext(ops[0].val, type));
			CC_V = 0;
			CC_C = 0;
			break;

		case 0x91:
		case 0xb1:
		case 0xd1: { /* cmpb/cmpw/cmpl */
			int32_t a = sext(ops[0].val, type), b = sext(ops[1].val, type);

			CC_N = (a < b);
			CC_Z = (a == b);
			CC_V = 0;
			CC_C = (maskby(ops[0].val, type) < maskby(ops[1].val, type));
			break;
		}
		
		case 0x8e:
		case 0xae:
		case 0xce: { /* mnegb/mnegw/mnegl */
			int64_t r = -sext64(ops[0].val, type);

			store_opnd(&ops[1], type, (uint32_t)r);
			setNZ(sext((uint32_t)r, type));
			CC_V = (sext64((uint32_t)r, type) != r);
			CC_C = (maskby((uint32_t)r, type) != 0);
			break;
		}

		case 0x92:
		case 0xb2:
		case 0xd2: { /* mcomb/mcomw/mcoml */
			uint32_t r = ~ops[0].val;

			store_opnd(&ops[1], type, r);
			cc_logical(r, type);
			break;
		}

		/* ---- extended multiply / divide ---- */

		case 0x7a: { /* emul  mulr.rl, muld.rl, add.rl, prod.wq */
			int64_t p = (int64_t)(int32_t)ops[0].val * (int64_t)(int32_t)ops[1].val + (int64_t)(int32_t)ops[2].val;

			store_opnd_q(&ops[3], (uint32_t)p, (uint32_t)(p >> 32));
			CC_N = p < 0;
			CC_Z = p == 0;
			CC_V = 0;
			CC_C = 0;
			break;
		}

		case 0x7b: { /* ediv  divr.rl, divd.rq, quo.wl, rem.wl */
			int64_t dvd = sq64(ops[1].val2, ops[1].val);
			int32_t dvr = (int32_t)ops[0].val;

			if (dvr == 0) {
				if (raise_trap_code(8, G_FPE_INTDIV))
					break; /* div0 -> SIGFPE (default action terminates) */

				CC_V = 1;
				store_opnd(&ops[2], TYPL, 0);
				store_opnd(&ops[3], TYPL, (uint32_t)dvd);
				break;
			}

			if (dvr == -1 && dvd == INT64_MIN) { /* would trap; quotient overflows */
				CC_V = 1;
				store_opnd(&ops[2], TYPL, (uint32_t)dvd);
				store_opnd(&ops[3], TYPL, 0);
				setNZ((int32_t)dvd);
				CC_C = 0;
				break;
			}

			int64_t q = dvd / dvr, r = dvd % dvr;
			CC_V = (q < -2147483648LL || q > 2147483647LL);
			store_opnd(&ops[2], TYPL, (uint32_t)q);
			store_opnd(&ops[3], TYPL, (uint32_t)r);
			setNZ((int32_t)q);
			CC_C = 0;
			break;
		}

		/* ---- shift / rotate (EIS) ---- */

		case 0x78: { /* ashl  count.rb, src.rl, dst.wl */
			int cnt = (int8_t)ops[0].val;
			int32_t s = ops[1].val;
			int32_t r;

			/* left shift through unsigned (shifting a negative signed value is UB);
			 * negative count is an arithmetic right shift, which signed >> already is
			 */

			if (cnt >= 0)
				r = (cnt >= 32) ? 0 : (int32_t)((uint32_t)s << cnt);
			else
				r = (cnt <= -32) ? (s < 0 ? -1 : 0) : (s >> (-cnt));

			store_opnd(&ops[2], TYPL, (uint32_t)r);
			setNZ(r);

			/* V <- left-shift overflow: a left shift loses significant bits if
			 * the value cannot be recovered by shifting back (a count >= the
			 * width loses everything nonzero).  A right shift or zero count
			 * never overflows.  ASHL always clears C.
			 */
			if (cnt <= 0)
				CC_V = 0;
			else if (cnt >= 32)
				CC_V = (s != 0);
			else
				CC_V = (r >> cnt) != s;

			CC_C = 0;
			break;
		}

		case 0x79: { /* ashq  count.rb, src.rq, dst.wq */
			int cnt = (int8_t)ops[0].val;
			int64_t s = sq64(ops[1].val2, ops[1].val);
			int64_t r;

			if (cnt >= 0)
				r = (cnt >= 64) ? 0 : (int64_t)((uint64_t)s << cnt);
			else
				r = (cnt <= -64) ? (s < 0 ? -1 : 0) : (s >> (-cnt));

			store_opnd_q(&ops[2], (uint32_t)r, (uint32_t)(r >> 32));
			CC_N = r < 0;
			CC_Z = r == 0;

			if (cnt <= 0) /* V <- left-shift overflow (see ashl) */
				CC_V = 0;
			else if (cnt >= 64)
				CC_V = (s != 0);
			else
				CC_V = (r >> cnt) != s;

			CC_C = 0;
			break;
		}

		case 0x9c: { /* rotl  count.rb, src.rl, dst.wl (rotate, count mod 32) */
			int n = (((int8_t)ops[0].val) % 32 + 32) % 32;
			uint32_t s = ops[1].val;
			uint32_t r = n ? ((s << n) | (s >> (32 - n))) : s;

			store_opnd(&ops[2], TYPL, r);
			setNZ((int32_t)r);
			CC_V = 0; /* ROTL: V<-0, C preserved (not cleared) */
			break;
		}

		/* ---- branches (conditional, byte displacement in ops[0]) ---- */

		case 0x12:
			BRANCH(!CC_Z, ops[0].addr);
			break; /* bneq */

		case 0x13:
			BRANCH(CC_Z, ops[0].addr);
			break; /* beql */

		case 0x14:
			BRANCH(!(CC_N || CC_Z), ops[0].addr);
			break; /* bgtr */

		case 0x15:
			BRANCH(CC_N || CC_Z, ops[0].addr);
			break; /* bleq */

		case 0x18:
			BRANCH(!CC_N, ops[0].addr);
			break; /* bgeq */

		case 0x19:
			BRANCH(CC_N, ops[0].addr);
			break; /* blss */

		case 0x1a:
			BRANCH(!(CC_C || CC_Z), ops[0].addr);
			break; /* bgtru */

		case 0x1b:
			BRANCH(CC_C || CC_Z, ops[0].addr);
			break; /* blequ */

		case 0x1c:
			BRANCH(!CC_V, ops[0].addr);
			break; /* bvc */

		case 0x1d:
			BRANCH(CC_V, ops[0].addr);
			break; /* bvs */

		case 0x1e:
			BRANCH(!CC_C, ops[0].addr);
			break; /* bgequ/bcc */

		case 0x1f:
			BRANCH(CC_C, ops[0].addr);
			break; /* blssu/bcs */

		case 0x11:
			R[PC] = ops[0].addr;
			break; /* brb */

		case 0x31:
			R[PC] = ops[0].addr;
			break; /* brw */

		case 0x17:
			R[PC] = ops[0].addr;
			break; /* jmp */

		/* ---- add-compare-branch (integer)  limit,add,index.m,disp.bw ---- */
		case 0x9d:
		case 0x3d:
		case 0xf1: { /* acbb/acbw/acbl  limit, add, index.m, disp.bw */
			int t = op == 0x9d ? TYPB : op == 0x3d ? TYPW
							       : TYPL;
			int32_t limit = sext(ops[0].val, t), add = sext(ops[1].val, t);
			int64_t sum = (int64_t)sext(ops[2].val, t) + add;
			int32_t idx = sext((uint32_t)sum, t);

			store_opnd(&ops[2], t, (uint32_t)sum);
			setNZ(idx);
			CC_V = (idx != sum); /* integer overflow of the add; C preserved */
			BRANCH(add >= 0 ? idx <= limit : idx >= limit, ops[3].addr);
			break;
		}

		/* ---- loop / add-compare-branch ---- */
		case 0xf4: { /* sobgeq  index.ml, disp.bb -- N/Z/V set, C preserved */
			int64_t d = (int64_t)(int32_t)ops[0].val - 1;
			int32_t x = (int32_t)d;

			store_opnd(&ops[0], TYPL, (uint32_t)x);
			setNZ(x);
			CC_V = ((int64_t)x != d); /* overflow: index was INT_MIN */
			BRANCH(x >= 0, ops[1].addr);
			break;
		}
		case 0xf5: { /* sobgtr */
			int64_t d = (int64_t)(int32_t)ops[0].val - 1;
			int32_t x = (int32_t)d;

			store_opnd(&ops[0], TYPL, (uint32_t)x);
			setNZ(x);
			CC_V = ((int64_t)x != d);
			BRANCH(x > 0, ops[1].addr);
			break;
		}
		case 0xf2: { /* aoblss  limit.rl, index.ml, disp.bb -- N/Z/V set, C preserved */
			int64_t d = (int64_t)(int32_t)ops[1].val + 1;
			int32_t x = (int32_t)d;

			store_opnd(&ops[1], TYPL, (uint32_t)x);
			setNZ(x);
			CC_V = ((int64_t)x != d); /* overflow: index was INT_MAX */
			BRANCH(x < (int32_t)ops[0].val, ops[2].addr);
			break;
		}
		case 0xf3: { /* aobleq */
			int64_t d = (int64_t)(int32_t)ops[1].val + 1;
			int32_t x = (int32_t)d;

			store_opnd(&ops[1], TYPL, (uint32_t)x);
			setNZ(x);
			CC_V = ((int64_t)x != d);
			BRANCH(x <= (int32_t)ops[0].val, ops[2].addr);
			break;
		}

		/* ---- bit tests / branch on bit (field base may be a register) ---- */

		case 0xe0:
		case 0xe1: { /* bbs/bbc  pos.rl, base.vb, disp.bb */
			int bit = field_bit(&ops[1], ops[0].val);

			BRANCH(op == 0xe0 ? bit : !bit, ops[2].addr);
			break;
		}

		case 0xe2:
		case 0xe3:
		case 0xe4:
		case 0xe5: { /* bbss/bbcs/bbsc/bbcc */
			uint32_t pos = ops[0].val;
			int bit = field_bit(&ops[1], pos);
			/* e2 bbss, e3 bbcs SET the bit; e4 bbsc, e5 bbcc CLEAR it */
			field_setbit(&ops[1], pos, (op == 0xe2 || op == 0xe3) ? 1 : 0);
			BRANCH((op == 0xe2 || op == 0xe4) ? bit : !bit, ops[2].addr);
			break;
		}

		case 0xe6:
		case 0xe7: { /* bbssi/bbcci (interlocked) -> same as bbss/bbcc */
			uint32_t pos = ops[0].val;
			int bit = field_bit(&ops[1], pos);

			field_setbit(&ops[1], pos, op == 0xe6 ? 1 : 0);
			BRANCH(op == 0xe6 ? bit : !bit, ops[2].addr);
			break;
		}

		case 0xe8:
		case 0xe9: { /* blbs/blbc  src.rl, disp.bb */
			int bit = ops[0].val & 1;

			BRANCH(op == 0xe8 ? bit : !bit, ops[1].addr);
			break;
		}


		/* ---- subroutine (jsb/bsb/rsb) ---- */

		case 0x16:
			R[SP] -= 4;
			w32(R[SP], R[PC]);
			R[PC] = ops[0].addr;
			break; /* jsb */

		case 0x10:
			R[SP] -= 4;
			w32(R[SP], R[PC]);
			R[PC] = ops[0].addr;
			break; /* bsbb */

		case 0x30:
			R[SP] -= 4;
			w32(R[SP], R[PC]);
			R[PC] = ops[0].addr;
			break; /* bsbw */

		case 0x05:
			R[PC] = r32(R[SP]);
			R[SP] += 4;
			break; /* rsb */

		/* ---- procedure call / return ---- */

		case 0xfb: { /* calls  numarg.rl, dst.ab */
			uint32_t n = ops[0].val, dst = ops[1].addr, i2;
			uint32_t arglist;
			/* push argument count word, forming the arg list on the stack */
			R[SP] -= 4;
			w32(R[SP], n);
			arglist = R[SP];
			(void)i2;
			do_call(dst, arglist, 1, n);
			break;
		}

		case 0xfa: { /* callg  arglist.ab, dst.ab */
			do_call(ops[1].addr, ops[0].addr, 0, 0);
			break;
		}

		case 0x04: /* ret */
			do_ret();
			break;

		/* ---- chmk (syscall) ---- */

		case 0xbc: { /* chmk  code.rw */
			ChmkPC = opc_pc;
			do_syscall(ops[0].val, R[AP] + 4);
			break;
		}

		/* ---- case ---- */

		case 0x8f:
		case 0xaf:
		case 0xcf: { /* caseb/casew/casel */
			int32_t sel = sext(ops[0].val, type), base = sext(ops[1].val, type), limit = (int32_t)maskby(ops[2].val, type);
			uint32_t tabbase = R[PC]; /* table of words follows */
			uint32_t idx = (uint32_t)(sel - base);

			if (idx <= (uint32_t)limit) {
				int16_t d = (int16_t)r16(tabbase + 2 * idx);

				R[PC] = tabbase + d;
			}
			else {
				R[PC] = tabbase + 2 * (limit + 1); /* fall through past table */
			}

			break;
		}

		/* ---- pushr / popr (register save/restore, used all over libc) ---- */

		case 0xbb: { /* pushr  mask.rw */
			uint32_t mask = ops[0].val, k;

			for (k = 16; k-- > 0;)

				if (mask & (1u << k)) {
					R[SP] -= 4;
					w32(R[SP], R[k]);
				}

			break;
		}

		case 0xba: { /* popr  mask.rw */
			uint32_t mask = ops[0].val, k;

			for (k = 0; k < 16; k++)

				if (mask & (1u << k)) {
					R[k] = r32(R[SP]);
					R[SP] += 4;
				}

			break;
		}

		/* ---- block move / compare (character strings) ---- */

		case 0x28: { /* movc3  len.rw, src.ab, dst.ab */
			/* completion regs (VAX spec, relied on by doprnt which
			 * comments "movcx gobbles registers"): r0=0, r1=src+len,
			 * r2=0, r3=dst+len, r4=0, r5=0.  Getting r1/r3/r5 wrong here
			 * fed doprnt's %f layout a garbage dest pointer.
			 * The spec also guarantees OVERLAP is handled (the result is
			 * as if the source were read in full first) -- NetBSD's libc
			 * memmove is just chunked movc3 on that guarantee.  A naive
			 * forward loop propagated the first byte when dst>src, which
			 * corrupted bzip2's move-to-front list: every decompression
			 * whose MTF stream moved a symbol up by >=2 produced wrong
			 * bytes ("abc" round-tripped as "aac").
			 */
			uint32_t len = ops[0].val & 0xffff, src = ops[1].addr, dst = ops[2].addr, k;

			if (dst > src && dst < src + len)

				for (k = len; k-- > 0;)
					wb(dst + k, rb(src + k));
			else

				for (k = 0; k < len; k++)
					wb(dst + k, rb(src + k));

			R[0] = 0;
			R[1] = src + len;
			R[2] = 0;
			R[3] = dst + len;
			R[4] = 0;
			R[5] = 0;
			CC_N = 0;
			CC_Z = 1;
			CC_V = 0;
			CC_C = 0;
			break;
		}

		case 0x2c: { /* movc5  len.rw,src.ab,fill.rb,dstlen.rw,dst.ab */
			/* completion: r0=MAX(slen-dlen,0), r1=src+MIN(slen,dlen),
			 * r2=0, r3=dst+dlen, r4=0, r5=0.  Same overlap guarantee as
			 * movc3 for the moved portion.
			 */
			uint32_t slen = ops[0].val & 0xffff, src = ops[1].addr, fill = ops[2].val & 0xff,
				 dlen = ops[3].val & 0xffff, dst = ops[4].addr, k;

			if (dst > src && dst < src + slen)

				for (k = dlen; k-- > 0;)
					wb(dst + k, k < slen ? rb(src + k) : fill);
			else

				for (k = 0; k < dlen; k++)
					wb(dst + k, k < slen ? rb(src + k) : fill);

			R[0] = slen > dlen ? slen - dlen : 0;
			R[1] = src + (slen < dlen ? slen : dlen);
			R[2] = 0;
			R[3] = dst + dlen;
			R[4] = 0;
			R[5] = 0;
			CC_N = (slen < dlen); /* N<-srclen LSS dstlen, C<-srclen LSSU dstlen (lengths >=0) */
			CC_Z = (slen == dlen);
			CC_V = 0;
			CC_C = (slen < dlen);
			break;
		}

		case 0x29: { /* cmpc3  len.rw, src1.ab, src2.ab */
			uint32_t len = ops[0].val & 0xffff, s1 = ops[1].addr, s2 = ops[2].addr, k;
			int c1 = 0, c2 = 0;

			for (k = 0; k < len; k++) {
				c1 = rb(s1 + k);
				c2 = rb(s2 + k);

				if (c1 != c2)
					break;
			}

			/* CC set by a CMPB of the last (differing) pair: N signed, C unsigned */
			CC_N = (int8_t)c1 < (int8_t)c2;
			CC_Z = (c1 == c2);
			CC_V = 0;
			CC_C = (unsigned)c1 < (unsigned)c2;
			R[0] = len - k;
			R[1] = s1 + k;
			R[2] = len - k;
			R[3] = s2 + k;
			break;
		}

		case 0x2e: { /* movtc  srclen.rw,src.ab,fill.rb,tbl.ab,dstlen.rw,dst.ab */
			/* translate each source byte through the 256-entry table, move to
			 * dst; if dst longer, pad with fill; if shorter, truncate. Like
			 * movc5 but table-translated; same completion-register spec.
			 * The VAX guarantees the result is as if the whole source were read
			 * before any store, so an overlapping dst>src must copy backward
			 * (mirroring movc3/movc5); a naive forward loop would translate
			 * bytes it had already overwritten.
			 */
			uint32_t slen = ops[0].val & 0xffff, src = ops[1].addr, fill = ops[2].val & 0xff,
				 tbl = ops[3].addr, dlen = ops[4].val & 0xffff, dst = ops[5].addr, k;

			if (dst > src && dst < src + slen)

				for (k = dlen; k-- > 0;)
					wb(dst + k, k < slen ? rb(tbl + rb(src + k)) : fill);
			else

				for (k = 0; k < dlen; k++)
					wb(dst + k, k < slen ? rb(tbl + rb(src + k)) : fill);

			R[0] = slen > dlen ? slen - dlen : 0;
			R[1] = src + (slen < dlen ? slen : dlen);
			R[2] = 0;
			R[3] = tbl;
			R[4] = 0;
			R[5] = dst + dlen;
			CC_N = (slen < dlen); /* N<-srclen LSS dstlen, C<-srclen LSSU dstlen */
			CC_Z = (slen == dlen);
			CC_V = 0;
			CC_C = (slen < dlen);
			break;
		}
		
		case 0x2f: { /* movtuc srclen.rw,src.ab,esc.rb,tbl.ab,dstlen.rw,dst.ab */
			/* translate source through the table to dst, stopping when the
			 * source or dest is exhausted OR a translated byte equals esc
			 * (that byte is NOT stored). Used by grep's fast character scan.
			 */
			uint32_t slen = ops[0].val & 0xffff, src = ops[1].addr, esc = ops[2].val & 0xff,
				 tbl = ops[3].addr, dlen = ops[4].val & 0xffff, dst = ops[5].addr, ii = 0, jj = 0;
			int escaped = 0;

			while (ii < slen && jj < dlen) {
				unsigned t = rb(tbl + rb(src + ii));

				if (t == esc) {
					escaped = 1;
					break;
				}

				wb(dst + jj, t);
				ii++;
				jj++;
			}

			/* Completion state: R0/R1 the untranslated source remainder, R4/R5
			 * the unfilled destination remainder (R4 was hard-wired 0, so a
			 * caller could not tell how much of the destination was used), R3
			 * the table.  The codes compare the ORIGINAL lengths -- N/Z/C are
			 * a CMPW of srclen against dstlen, not a report on the escape --
			 * and V alone flags escape termination. */
			R[0] = slen - ii;
			R[1] = src + ii;
			R[2] = 0;
			R[3] = tbl;
			R[4] = dlen - jj;
			R[5] = dst + jj;
			CC_N = (slen < dlen);
			CC_Z = (slen == dlen);
			CC_V = escaped;
			CC_C = (slen < dlen); /* lengths are 0..65535, so LSS == LSSU */
			break;
		}

		case 0x3a: { /* locc  char.rb, len.rw, addr.ab -- find char */
			uint32_t ch = ops[0].val & 0xff, len = ops[1].val & 0xffff, a = ops[2].addr, k;

			for (k = 0; k < len; k++)

				if (rb(a + k) == ch)
					break;

			CC_N = 0; /* LOCC: N<-0, Z<-R0==0, V<-0, C<-0 */
			CC_Z = (k == len);
			CC_V = 0;
			CC_C = 0;
			R[0] = len - k;
			R[1] = a + k;
			break;
		}

		case 0x3b: { /* skpc  char.rb, len.rw, addr.ab -- skip char */
			uint32_t ch = ops[0].val & 0xff, len = ops[1].val & 0xffff, a = ops[2].addr, k;

			for (k = 0; k < len; k++)

				if (rb(a + k) != ch)
					break;

			CC_N = 0; /* SKPC: N<-0, Z<-R0==0, V<-0, C<-0 */
			CC_Z = (k == len);
			CC_V = 0;
			CC_C = 0;
			R[0] = len - k;
			R[1] = a + k;
			break;
		}

		case 0x2a:
		case 0x2b: { /* scanc/spanc  len.rw,addr.ab,tbl.ab,mask.rb */
			uint32_t len = ops[0].val & 0xffff, a = ops[1].addr, tbl = ops[2].addr, mask = ops[3].val & 0xff, k;
			int want = (op == 0x2a); /* scanc: stop when (tbl[c]&mask)!=0; spanc: when ==0 */

			for (k = 0; k < len; k++) {
				int hit = (rb(tbl + rb(a + k)) & mask) != 0;

				if (hit == want)
					break;
			}

			CC_N = 0;
			CC_Z = (k == len);
			CC_V = 0;
			CC_C = 0;
			R[0] = len - k;
			R[1] = a + k;
			R[2] = 0;
			R[3] = tbl;
			break;
		}

		case 0x2d: { /* cmpc5  len1.rw,src1.ab,fill.rb,len2.rw,src2.ab */
			uint32_t l1 = ops[0].val & 0xffff, s1 = ops[1].addr, fill = ops[2].val & 0xff,
				 l2 = ops[3].val & 0xffff, s2 = ops[4].addr, k, mx = l1 > l2 ? l1 : l2;
			int c1 = 0, c2 = 0;

			for (k = 0; k < mx; k++) {
				c1 = k < l1 ? rb(s1 + k) : fill;
				c2 = k < l2 ? rb(s2 + k) : fill;

				if (c1 != c2)
					break;
			}

			/* CC set by a CMPB of the last (differing) pair: N signed, C unsigned */
			CC_N = (int8_t)c1 < (int8_t)c2;
			CC_Z = (c1 == c2);
			CC_V = 0;
			CC_C = (unsigned)c1 < (unsigned)c2;
			R[0] = k < l1 ? l1 - k : 0;
			R[1] = s1 + (k < l1 ? k : l1);
			R[2] = k < l2 ? l2 - k : 0;
			R[3] = s2 + (k < l2 ? k : l2);
			break;
		}

		case 0x39: { /* matchc  objlen.rw,obj.ab,srclen.rw,src.ab -- find substring */
			uint32_t ol = ops[0].val & 0xffff, ob = ops[1].addr, sl = ops[2].val & 0xffff, sb = ops[3].addr, ii, jj;
			int found = 0;

			if (ol == 0) {
				found = 1;
				ii = 0;
			} /* empty object matches at start */
			else

				for (ii = 0; ii + ol <= sl; ii++) {
					for (jj = 0; jj < ol && rb(sb + ii + jj) == rb(ob + jj); jj++)
						;

					if (jj == ol) {
						found = 1;
						break;
					}
				}

			CC_N = 0;
			CC_Z = found;
			CC_V = 0;
			CC_C = 0;

			if (found) {
				R[0] = 0;
				R[1] = ob + ol;
				R[2] = sl - (ii + ol);
				R[3] = sb + ii + ol;
			}
			else {
				R[0] = ol;
				R[1] = ob;
				R[2] = 0;
				R[3] = sb + sl;
			}

			break;
		}

		/* ---- bit field extract/insert (used by struct bitfields, ffs) ---- */
		/* VAX variable bit-field size is 0..32 (a byte operand); a size of 32
		 * means the whole longword.  Masking with 0x1f wrongly folds 32 -> 0,
		 * so every "extract a full 32-bit field" (which pcc emits for a plain
		 * (unsigned) cast as `extzv $0,$32`) returned 0.  Keep the byte value,
		 * clamp to 32, and skip sign-extension when size==32 (v already fills
		 * the longword, and 1u<<32 would be UB).
		 */

		case 0xee:
		case 0xef: { /* extv/extzv  pos.rl,size.rb,base.vb,dst.wl */
			int32_t pos = (int32_t)ops[0].val;
			int size = ops[1].val & 0xff;

			if (size > 32) { /* a field wider than a longword is a reserved operand */
				RESERVED_OPERAND("variable-bit-field size > 32");
				break;
			}

			uint32_t v = size ? field_extract(&ops[2], pos, size) : 0;

			if (op == 0xee && size && size < 32 && (v & (1u << (size - 1))))
				v |= ~((1u << size) - 1); /* sign-extend extv */

			static int bfdbg = -1; /* APSIM_BFDBG: log every extract -- this is how
						* the bzip2 movc3 bug was cornered (proving the
						* bit reader innocent byte by byte)
						*/

			if (bfdbg < 0)
				bfdbg = !!getenv("APSIM_BFDBG");

			if (bfdbg)
				fprintf(stderr, "[extzv pc=%08x pos=%d size=%d %s%x base=%08x -> %08x]\n",
					opc_pc, pos, size, ops[2].isreg ? "r" : "m",
					ops[2].isreg ? (uint32_t)ops[2].reg : ops[2].addr,
					ops[2].isreg ? R[ops[2].reg] : r32(ops[2].addr), v);

			store_opnd(&ops[3], TYPL, v);
			setNZ((int32_t)v);
			CC_V = 0;
			CC_C = 0;
			break;
		}

		case 0xf0: { /* insv  src.rl,pos.rl,size.rb,base.vb */
			int32_t pos = (int32_t)ops[1].val;
			int size = ops[2].val & 0xff;

			if (size > 32) { /* a field wider than a longword is a reserved operand */
				RESERVED_OPERAND("variable-bit-field size > 32");
				break;
			}

			uint32_t src = ops[0].val;
			int k;

			for (k = 0; k < size; k++)
				field_setbit(&ops[3], (uint32_t)(pos + k), (src >> k) & 1);

			break;
		}

		case 0xec:
		case 0xed: { /* cmpv/cmpzv  pos.rl,size.rb,base.vb,src.rl */
			int32_t pos = (int32_t)ops[0].val;
			int size = ops[1].val & 0xff;

			if (size > 32) { /* a field wider than a longword is a reserved operand */
				RESERVED_OPERAND("variable-bit-field size > 32");
				break;
			}

			uint32_t f = size ? field_extract(&ops[2], pos, size) : 0;

			if (op == 0xec && size && size < 32 && (f & (1u << (size - 1))))
				f |= ~((1u << size) - 1); /* sign-extend cmpv */

			int32_t fv = (int32_t)f, sv = (int32_t)ops[3].val;
			CC_N = fv < sv;
			CC_Z = fv == sv;
			CC_V = 0;
			CC_C = ((uint32_t)fv < (uint32_t)sv);
			break;
		}

		case 0x58: { /* adawi  src.rw, dst.mw -- (interlocked) add word */
			int32_t a = (int16_t)ops[1].val, b = (int16_t)ops[0].val, r = a + b;

			store_opnd(&ops[1], TYPW, (uint32_t)r);
			setNZ((int16_t)r);
			CC_V = ((int16_t)r != r);
			CC_C = (((uint32_t)(a & 0xffff) + (uint32_t)(b & 0xffff)) >> 16) & 1;
			break;
		}

		case 0xea:
		case 0xeb: { /* ffs/ffc  startpos.rl,size.rb,base.vb,findpos.wl */
			int32_t pos = (int32_t)ops[0].val;
			int size = ops[1].val & 0xff;

			if (size > 32) { /* a field wider than a longword is a reserved operand */
				RESERVED_OPERAND("variable-bit-field size > 32");
				break;
			}

			int k, found = -1, want = (op == 0xea) ? 1 : 0;

			for (k = 0; k < size; k++)

				if (field_bit(&ops[2], (uint32_t)(pos + k)) == want) {
					found = pos + k;
					break;
				}

			if (found >= 0) {
				store_opnd(&ops[3], TYPL, found);
				CC_Z = 0;
			}
			else {
				store_opnd(&ops[3], TYPL, pos + size);
				CC_Z = 1;
			}

			CC_N = 0;
			CC_V = 0;
			CC_C = 0;
			break;
		}

		/* ---- packed decimal / editpc (printf number formatting) ---- */

		case 0xf9: /* cvtlp  src.rl, len.rw, dst.ab */
			cvtlp((int32_t)ops[0].val, ops[1].val & 0xffff, ops[2].addr);
			break;

		case 0x38: /* editpc  len.rw, src.ab, pattern.ab, dst.ab */
			editpc(ops[0].val & 0xffff, ops[1].addr, ops[2].addr, ops[3].addr);
			break;
			
		case 0x34: { /* movp  len.rw, src.ab, dst.ab */
			int len = ops[0].val & 0xffff, nb = len / 2 + 1, k;

			for (k = 0; k < nb; k++)
				wb(ops[2].addr + k, rb(ops[1].addr + k));

			CC_N = packed_sign_neg(ops[1].addr, len);
			CC_V = 0;
			CC_C = 0;
			int z = 1, j;

			for (j = 0; j < len; j++)

				if (packed_digit(ops[1].addr, len, j))
					z = 0;

			CC_Z = z;
			CC_N &= !z;
			break;
		}

		case 0x36: { /* cvtpl  len.rw, src.ab, dst.wl */
			int len = ops[0].val & 0xffff, k;
			int64_t v = 0;

			for (k = 0; k < len; k++)
				v = v * 10 + packed_digit(ops[1].addr, len, k);

			if (packed_sign_neg(ops[1].addr, len))
				v = -v;

			store_opnd(&ops[2], TYPL, (uint32_t)v);
			setNZ((int32_t)v);
			CC_V = 0;
			CC_C = 0;
			break;
		}

		case 0x20: { /* addp4  len1,src1,len2,dst (dst += src1) */
			int l2 = ops[2].val & 0xffff;

			cvtlp(packed_to_i64(ops[1].addr, ops[0].val & 0xffff) + packed_to_i64(ops[3].addr, l2), l2, ops[3].addr);
			break;
		}

		case 0x22: { /* subp4  len1,src1,len2,dst (dst -= src1) */
			int l2 = ops[2].val & 0xffff;

			cvtlp(packed_to_i64(ops[3].addr, l2) - packed_to_i64(ops[1].addr, ops[0].val & 0xffff), l2, ops[3].addr);
			break;
		}

		case 0x21: { /* addp6  l1,src1,l2,src2,l3,dst (dst = src1+src2) */
			cvtlp(packed_to_i64(ops[1].addr, ops[0].val & 0xffff) + packed_to_i64(ops[3].addr, ops[2].val & 0xffff), ops[4].val & 0xffff, ops[5].addr);
			break;
		}

		case 0x23: { /* subp6  l1,src1,l2,src2,l3,dst (dst = src2-src1) */
			cvtlp(packed_to_i64(ops[3].addr, ops[2].val & 0xffff) - packed_to_i64(ops[1].addr, ops[0].val & 0xffff), ops[4].val & 0xffff, ops[5].addr);
			break;
		}

		case 0x25: { /* mulp  l1,src1,l2,src2,l3,dst (dst = src1*src2) */
			cvtlp(packed_to_i64(ops[1].addr, ops[0].val & 0xffff) * packed_to_i64(ops[3].addr, ops[2].val & 0xffff), ops[4].val & 0xffff, ops[5].addr);
			break;
		}

		case 0x27: { /* divp  l1,src1,l2,src2,l3,dst (dst = src2/src1) */
			int64_t d = packed_to_i64(ops[1].addr, ops[0].val & 0xffff);

			if (d == 0) {
				/* decimal divide by zero: the VAX calls it ATRP_FLTDIV,
				 * sharing the code with a floating divisor of zero */
				if (raise_trap_code(8, G_FPE_FLTDIV))
					break;

				CC_V = 1;
				break;
			} /* div0 -> SIGFPE (default action terminates) */

			cvtlp(packed_to_i64(ops[3].addr, ops[2].val & 0xffff) / d, ops[4].val & 0xffff, ops[5].addr);
			break;
		}

		case 0x35: { /* cmpp3  len,src1,src2 */
			int len = ops[0].val & 0xffff;
			int64_t a = packed_to_i64(ops[1].addr, len), b2 = packed_to_i64(ops[2].addr, len);

			CC_N = a < b2;
			CC_Z = a == b2;
			CC_V = 0;
			CC_C = 0;
			break;
		}

		case 0x37: { /* cmpp4  len1,src1,len2,src2 */
			int64_t a = packed_to_i64(ops[1].addr, ops[0].val & 0xffff), b2 = packed_to_i64(ops[3].addr, ops[2].val & 0xffff);

			CC_N = a < b2;
			CC_Z = a == b2;
			CC_V = 0;
			CC_C = 0;
			break;
		}

		case 0x08: { /* cvtps  srclen,src(packed),dstlen,dst(leading separate) */
			int sl = ops[0].val & 0xffff, dl = ops[2].val & 0xffff, k;
			int64_t v = packed_to_i64(ops[1].addr, sl), a = v < 0 ? -v : v;
			uint32_t dst = ops[3].addr;

			wb(dst, v < 0 ? '-' : '+'); /* separate leading sign byte */

			for (k = dl - 1; k >= 0; k--) {
				wb(dst + 1 + k, '0' + (int)(a % 10));
				a /= 10;
			}

			CC_N = v < 0;
			CC_Z = (v == 0);
			CC_V = (a != 0);
			CC_C = 0;

			if (v == 0)
				CC_N = 0;

			break;
		}

		case 0x09: { /* cvtsp  srclen,src(leading separate),dstlen,dst(packed) */
			int sl = ops[0].val & 0xffff, dl = ops[2].val & 0xffff, k;
			int64_t v = 0;
			uint32_t src = ops[1].addr;
			int neg = (rb(src) == '-');

			for (k = 0; k < sl; k++) {
				int c = rb(src + 1 + k);

				if (c >= '0' && c <= '9')
					v = v * 10 + (c - '0');
			}

			cvtlp(neg ? -v : v, dl, ops[3].addr);
			break;
		}

		case 0x24: { /* cvtpt  srclen,src(packed),tbl,dstlen,dst(trailing) */
			int sl = ops[0].val & 0xffff, dl = ops[3].val & 0xffff, k;
			uint32_t src = ops[1].addr, tbl = ops[2].addr, dst = ops[4].addr;
			int signnib = rb(src + sl / 2) & 0xf;

			for (k = 0; k < dl; k++) {
				int dig = (k < dl - sl) ? 0 : packed_digit(src, sl, k - (dl - sl));

				if (k == dl - 1)
					wb(dst + k, rb(tbl + ((dig << 4) | signnib))); /* sign overpunched via table */
				else
					wb(dst + k, '0' + dig);
			}

			int64_t v = packed_to_i64(src, sl);
			CC_N = v < 0;
			CC_Z = (v == 0);
			CC_V = 0;
			CC_C = 0;
			break;
		}

		case 0x26: { /* cvttp  srclen,src(trailing),tbl,dstlen,dst(packed) */
			int sl = ops[0].val & 0xffff, dl = ops[3].val & 0xffff, k;
			int64_t v = 0;
			uint32_t src = ops[1].addr, tbl = ops[2].addr;
			int neg = 0;

			for (k = 0; k < sl; k++) {
				int c = rb(src + k);

				if (k == sl - 1) {
					int t = rb(tbl + c);

					v = v * 10 + (t & 0xf);
					neg = ((t & 0xf0) == 0xd0);
				} /* last: digit+sign via table */
				else
					v = v * 10 + ((c - '0') & 0xf);
			}

			cvtlp(neg ? -v : v, dl, ops[4].addr);
			break;
		}

		case 0x0b: { /* crc  tbl.ab, inicrc.rl, strlen.rw, stream.ab */
			uint32_t crc = ops[1].val, tbl = ops[0].addr, len = ops[2].val & 0xffff, s = ops[3].addr, ii;

			for (ii = 0; ii < len; ii++) {
				crc ^= rb(s + ii);
				crc = (crc >> 4) ^ r32(tbl + ((crc & 0xf) << 2));
				crc = (crc >> 4) ^ r32(tbl + ((crc & 0xf) << 2));
			}

			R[0] = crc;
			setNZ((int32_t)crc);
			CC_V = 0;
			CC_C = 0;
			R[1] = 0;
			R[2] = 0;
			R[3] = s + len;
			break;
		}

		case 0xf8: { /* ashp  cnt.rb,srclen.rw,src.ab,round.rb,dstlen.rw,dst.ab */
			int cnt = (int8_t)ops[0].val, sl = ops[1].val & 0xffff, round = ops[3].val & 0xf,
			    dl = ops[4].val & 0xffff, k;
			int64_t v = 0;

			for (k = 0; k < sl; k++)
				v = v * 10 + packed_digit(ops[2].addr, sl, k);

			if (packed_sign_neg(ops[2].addr, sl))
				v = -v;

			if (cnt >= 0) {
				while (cnt--)
					v *= 10;
			}
			else {
				int c = -cnt;
				int64_t av = v < 0 ? -v : v;
				int lastdrop = 0;

				while (c--) {
					lastdrop = av % 10;
					av /= 10;
				}

				if (round && lastdrop >= 5)
					av++; /* round-half-up */

				v = v < 0 ? -av : av;
			}

			cvtlp(v, dl, ops[5].addr);
			break;
		}

		/* ---- misc used by libc ---- */

		case 0xb8: { /* bispsw src.rw -- OR into the PSW: the condition codes
			      * (bits 0..3) and the four trap enables (bits 4..7).
			      * libc's wait3 uses `bispsw $0xf` as its marker.
			      */
			int v = ops[0].val & 0xffff;

			if (v & 0xff00) { /* PSW<15:8> is MBZ */
				RESERVED_OPERAND("BISPSW mask sets PSW<15:8>");
				break;
			}

			if (v & 1)
				CC_C = 1;

			if (v & 2)
				CC_V = 1;

			if (v & 4)
				CC_Z = 1;

			if (v & 8)
				CC_N = 1;

			PswTrap |= (uint32_t)v & PSW_TRAPS;
			break;
		}

		case 0xb9: { /* bicpsw src.rw -- clear PSW bits (AND ~) */
			int v = ops[0].val & 0xffff;

			if (v & 0xff00) { /* PSW<15:8> is MBZ */
				RESERVED_OPERAND("BICPSW mask sets PSW<15:8>");
				break;
			}

			if (v & 1)
				CC_C = 0;

			if (v & 2)
				CC_V = 0;

			if (v & 4)
				CC_Z = 0;

			if (v & 8)
				CC_N = 0;

			PswTrap &= ~((uint32_t)v & PSW_TRAPS);
			break;
		}

		case 0xdc: { /* movpsl -- the condition codes and the trap enables; the
			      * privileged half of the PSL (IPL, CUR/PRV mode, IS, FPD,
			      * CM) reads as zero, which is what a user-mode program
			      * running at IPL 0 in user mode would see anyway apart
			      * from CUR/PRV.
			      */
			uint32_t psl = (CC_N << 3) | (CC_Z << 2) | (CC_V << 1) | CC_C |
				       (PswTrap & PSW_TRAPS);

			store_opnd(&ops[0], TYPL, psl);
			break;
		}

		default:
			/* floating-point ops routed to fp_op if recognized there */
			if (fp_dispatch(op, ops, type))
				break;

			if (raise_fault(4)) {
				R[PC] = opc_pc;
				break;
			} /* -> SIGILL (else gap stays visible) */

			die("unimplemented opcode 0x%02x %s (pc=0x%08x)", op, od->name, opc_pc);
		}

		if (MemFault) { /* a STORE named an address that does not exist.  The
				 * instruction body has run, so its side effects
				 * stand; only the specifiers' are rolled back. */
			MemFault = 0;
			sfx_undo();
			R[PC] = opc_pc;

			if (raise_trap_code(11, G_SEGV_MAPERR))
				continue; /* -> SIGSEGV (default action terminates) */

			die("memory fault at 0x%08x in %s, and SIGSEGV is ignored/blocked (pc=0x%08x)",
			    MemFaultVa, od->name, opc_pc);
		}

		if (ResOpFault) { /* mandatory fault: the instruction does not execute */
			int fsig = ResOpFault, fcode = ResOpCode;

			ResOpFault = 0;
			sfx_undo(); /* a fault, so the instruction is restartable: the
				     * specifiers' side effects go back too */
			R[PC] = opc_pc;

			if (raise_trap_code(fsig, fcode))
				continue; /* SIGILL/SIGFPE (default action terminates) */

			die("%s in %s, and signal %d is ignored/blocked (pc=0x%08x)",
			    ResOpWhat, od->name, fsig, opc_pc);
		}

		/* Arithmetic TRAPS.  Unlike everything above, the instruction has
		 * already completed and its result is stored; the architecture
		 * raises the signal after the fact, with PC past the instruction,
		 * and only when the program asked for it via the PSW enable. */
		if (CC_V && (PswTrap & (PSW_IV | PSW_DV)) &&
		    (((PswTrap & PSW_IV) && op_int_overflow(op)) ||
		     ((PswTrap & PSW_DV) && op_dec_overflow(op)))) {
			/* The VAX names these two separately (ATRP_INTOVF and
			 * ATRP_DECOVF) but the si_code set has no decimal
			 * member, so both surface as FPE_INTOVF.  A return of 0
			 * means the guest has SIGFPE ignored or blocked: the
			 * truncated result simply stands, which is what the
			 * hardware leaves behind as well. */
			raise_trap_code(8, G_FPE_INTOVF);
		}

		if (TraceStep) {
			TraceStep = 0;
			Pending[5] = 1;
			SigRaised = 1;
			GSI[5].code = 2;
		} /* PT_STEP: SIGTRAP, si_code TRAP_TRACE
		   * after exactly one instruction -> trace-stop
		   */
	}
}

/* Store a floating-to-integer convert's result, and set the codes.
 *
 * Fourteen instructions end here -- cvt{f,d,g,h}{b,w,l} and the rounded
 * cvtr{f,d,g,h}l -- differing only in the source format and the destination
 * WIDTH.  The width is the whole of the difference that matters: the value is
 * always produced as a longword and then truncated, so V means "the longword
 * did not fit the destination", which is a different expression for each
 * width.  Written out at each case, that was fourteen chances to get one
 * wrong -- and a wrong V is invisible until something branches on it, which is
 * exactly how the longword ALU's condition-code bugs survived as long as they
 * did.  One copy, used fourteen times.
 */

static int
cvt_store_int(struct opnd *o, int type, int32_t r, int ovf)
{
	if (type == TYPB) {
		store_opnd(o, TYPB, (uint32_t)r & 0xff);
		setNZ((int8_t)r);
		CC_V = (ovf || r != (int8_t)r);
	}
	else if (type == TYPW) {
		store_opnd(o, TYPW, (uint32_t)r & 0xffff);
		setNZ((int16_t)r);
		CC_V = (ovf || r != (int16_t)r);
	}
	else {
		store_opnd(o, TYPL, (uint32_t)r);
		setNZ(r);
		CC_V = ovf;
	}

	CC_C = 0;
	return 1;
}

/* ---- FP11 floating point ----------------------------------------------- *
 * VAX F/D formats: sign, 8-bit excess-128 exponent, hidden-1 fraction,
 * stored word-swapped.  The normalized fraction is in [0.5,1) -- the hidden
 * bit has weight 1/2 -- so a stored (sign,exp,frac) denotes
 *   (1 + frac/2^fbits) * 2^(exp-129)
 * (the -129, not -128, is the /2 for the hidden bit being the half place;
 * getting this wrong made every constant read 2x too large).
 */
/* (The former host-`double` VAX-float converters lived here.  All FP is now
 * done bit-exactly in software via cross/vaxfp.h -- no host float/double is
 * used anywhere in the instruction emulation, so results are identical on
 * every host.)
 */
/* ---- bit-exact (softfloat) helpers: unpack raw operand, store Vfp, set CC --
 * The removed host-double path was 3 mantissa bits short of VAX D and did not
 * reproduce real-VAX results; these use vaxfp.h so add/sub/mul/div/cmp/mov/mneg
 * and F<->D/int converts are bit-for-bit correct (verified: apsim then rebuilds
 * the genuine libnm.a byte-for-byte).
 */

/* Turn a pack's range report into the fault the architecture asks for.  Returns
 * 1 when the destination must be left alone.
 *
 * Overflow is unconditional; underflow is a fault only when the program has
 * enabled it in PSW<FU>, and otherwise is not an exception at all -- the zero
 * the pack already produced IS the defined result.  That asymmetry is why this
 * cannot live down in vaxfp.h: the enable is machine state, and vaxfp is shared
 * with the assembler, which has no machine.
 */

static int
fp_range_fault(int ovf)
{
	if (ovf > 0) {
		FP_FAULT(G_FPE_FLTOVF, "floating overflow");
		return 1;
	}

	if (ovf < 0 && (PswTrap & PSW_FU)) {
		FP_FAULT(G_FPE_FLTUND, "floating underflow");
		return 1;
	}

	return 0;
}

static Vfp
vfp_op(struct opnd *o, int isd)
{
	Vfp v = isd ? vfp_unpack_d(o->val, o->val2) : vfp_unpack_f(o->val);

	if (v.cls == VFP_ROP) /* sign=1, exp=0: the VAX reserved encoding */
		RESERVED_OPERAND("reserved floating operand");

	return v;
}

static void
vfp_setcc(Vfp v)
{
	CC_N = (v.cls == VFP_NORM && v.sign);
	CC_Z = (v.cls == VFP_ZERO);
	CC_V = 0;
	CC_C = 0;
}

static int
vfp_store(struct opnd *o, Vfp v, int isd)
{
	uint32_t lo, hi, f;
	int ovf;

	if (ResOpFault) /* a fault is already pending: leave the destination alone */
		return 1;

	if (isd) {
		vfp_pack_d_ovf(v, &lo, &hi, &ovf);

		if (fp_range_fault(ovf))
			return 1;

		store_opnd_q(o, lo, hi);
	}
	else {
		f = vfp_pack_f_ovf(v, &ovf);

		if (fp_range_fault(ovf))
			return 1;

		store_opnd(o, TYPF, f);
	}

	vfp_setcc(v);

	return 1;
}

/* G_floating (0xFD escape, 8 bytes): reuses Vfp/vaxfp; opcode low byte mirrors
 * the F range (addg2=0x40 like addf2, movg=0x50 like movf).  H_floating uses
 * the 128-bit Hfp path over the 16-byte (val..val4) operand descriptor.
 */

static Vfp
vfp_op_g(struct opnd *o)
{
	Vfp v = vfp_unpack_g(o->val, o->val2);

	if (v.cls == VFP_ROP)
		RESERVED_OPERAND("reserved floating operand");

	return v;
}

static int
vfp_store_g(struct opnd *o, Vfp v)
{
	uint32_t lo, hi;
	int ovf;

	if (ResOpFault)
		return 1;

	vfp_pack_g_ovf(v, &lo, &hi, &ovf);

	if (fp_range_fault(ovf))
		return 1;

	store_opnd_q(o, lo, hi);
	vfp_setcc(v);
	return 1;
}

static Hfp
hfp_op(struct opnd *o)
{
	Hfp v = hfp_unpack(o->val, o->val2, o->val3, o->val4);

	if (v.cls == VFP_ROP)
		RESERVED_OPERAND("reserved floating operand");

	return v;
}

static void
hfp_setcc(Hfp v)
{
	CC_N = (v.cls == VFP_NORM && v.sign);
	CC_Z = (v.cls == VFP_ZERO);
	CC_V = 0;
	CC_C = 0;
}

static int
hfp_store(struct opnd *o, Hfp v)
{
	uint32_t a, b, c, d;
	int ovf;

	if (ResOpFault)
		return 1;

	hfp_pack_ovf(v, &a, &b, &c, &d, &ovf);

	if (fp_range_fault(ovf))
		return 1;

	store_opnd_o(o, a, b, c, d);
	hfp_setcc(v);
	return 1;
}

/* Floating divide with the VAX's divide-by-zero FAULT.  vaxfp's vfp_div/hfp_div
 * return a reserved operand for a zero divisor because they have no channel to
 * signal one; the architecture requires an ARITHMETIC fault here (SIGFPE), a
 * different signal from the reserved-operand fault (SIGILL), so the distinction
 * is drawn at this layer.  (The vector unit's divide is deliberately not routed
 * through this: vector arithmetic exceptions are recorded in vector state rather
 * than faulting the scalar instruction.)
 */

static Vfp
fdiv(Vfp a, Vfp b, int fb)
{
	if (b.cls == VFP_ZERO) {
		FP_FAULT(G_FPE_FLTDIV, "floating divide by zero");
		return a;
	}

	return vfp_div(a, b, fb);
}

static Hfp
hdiv(Hfp a, Hfp b)
{
	if (b.cls == VFP_ZERO) {
		FP_FAULT(G_FPE_FLTDIV, "floating divide by zero");
		return a;
	}

	return hfp_div(a, b);
}

/* EMOD's multiplier-extension operand.  mulrx supplies additional LOW-ORDER
 * fraction bits that widen the multiplier before the product is formed: 8 bits
 * for F and D, 11 for G, 15 for H.  apsim ignored the operand outright, so every
 * EMOD produced a slightly wrong product -- and therefore a wrong integer/
 * fraction split, which is the whole point of the instruction.
 *
 * The bits land immediately below the multiplier's existing significand, and the
 * unpackers leave exactly that much room: vfp_unpack puts the significand's LSB
 * at bit 40 (F, 24 bits), bit 8 (D, 56) and bit 11 (G, 53), and hfp_unpack at
 * bit 15 (H, 113) -- so the extension occupies [lsb-bits, lsb-1].
 */

static Vfp
vfp_extend(Vfp v, uint32_t ext, int bits, int lsb)
{
	if (v.cls == VFP_NORM)
		v.sig |= (uint64_t)(ext & ((1u << bits) - 1)) << (lsb - bits);

	return v;
}

static Hfp
hfp_extend(Hfp v, uint32_t ext, int bits, int lsb)
{
	if (v.cls == VFP_NORM)
		v.sig |= (__uint128_t)(ext & ((1u << bits) - 1)) << (lsb - bits);

	return v;
}

static int
fp_dispatch_gh(int op, struct opnd *ops)
{
	switch (op) {
		/* ---- G arithmetic (2- & 3-operand; sub/div = ops[1] OP ops[0]) ---- */
		case 0x140:
			return vfp_store_g(&ops[1], vfp_add(vfp_op_g(&ops[1]), vfp_op_g(&ops[0]), VAXFP_FBITS_G));
		
		case 0x141:
			return vfp_store_g(&ops[2], vfp_add(vfp_op_g(&ops[0]), vfp_op_g(&ops[1]), VAXFP_FBITS_G));
		
		case 0x142:
			return vfp_store_g(&ops[1], vfp_sub(vfp_op_g(&ops[1]), vfp_op_g(&ops[0]), VAXFP_FBITS_G));
		
		case 0x143:
			return vfp_store_g(&ops[2], vfp_sub(vfp_op_g(&ops[1]), vfp_op_g(&ops[0]), VAXFP_FBITS_G));
		
		case 0x144:
			return vfp_store_g(&ops[1], vfp_mul(vfp_op_g(&ops[1]), vfp_op_g(&ops[0]), VAXFP_FBITS_G));
		
		case 0x145:
			return vfp_store_g(&ops[2], vfp_mul(vfp_op_g(&ops[0]), vfp_op_g(&ops[1]), VAXFP_FBITS_G));
		
		case 0x146:
			return vfp_store_g(&ops[1], fdiv(vfp_op_g(&ops[1]), vfp_op_g(&ops[0]), VAXFP_FBITS_G));
		
		case 0x147:
			return vfp_store_g(&ops[2], fdiv(vfp_op_g(&ops[1]), vfp_op_g(&ops[0]), VAXFP_FBITS_G));
		
		case 0x150: { /* movg -- MOV preserves C */
			int savec = CC_C, rc = vfp_store_g(&ops[1], vfp_op_g(&ops[0]));

			CC_C = savec;
			return rc;
		}
		
		case 0x152:
			return vfp_store_g(&ops[1], vfp_neg(vfp_op_g(&ops[0]))); /* mnegg */
		
		case 0x153:
			vfp_setcc(vfp_op_g(&ops[0]));
			return 1; /* tstg  */
		
		case 0x151: {
			int c = vfp_cmp(vfp_op_g(&ops[0]), vfp_op_g(&ops[1])); /* cmpg  */

			CC_N = c < 0;
			CC_Z = c == 0;
			CC_V = 0;
			CC_C = 0;
			return 1;
		}

		/* ---- G conversions ---- */
		
		case 0x133:
			return vfp_store(&ops[1], vfp_round_to(vfp_op_g(&ops[0]), VAXFP_FBITS_F), 0); /* cvtgf */
		
		case 0x199:
			return vfp_store_g(&ops[1], vfp_op(&ops[0], 0)); /* cvtfg */
		
		case 0x14c:
			return vfp_store_g(&ops[1], vfp_from_long((int8_t)ops[0].val)); /* cvtbg */
		
		case 0x14d:
			return vfp_store_g(&ops[1], vfp_from_long((int16_t)ops[0].val)); /* cvtwg */
		
		case 0x14e:
			return vfp_store_g(&ops[1], vfp_from_long((int32_t)ops[0].val)); /* cvtlg */
		
		case 0x148: {
			int ovf;
			int32_t r = vfp_to_long_ovf(vfp_op_g(&ops[0]), 0, &ovf);

			return cvt_store_int(&ops[1], TYPB, r, ovf);
		} /* cvtgb */

		case 0x149: {
			int ovf;
			int32_t r = vfp_to_long_ovf(vfp_op_g(&ops[0]), 0, &ovf);

			return cvt_store_int(&ops[1], TYPW, r, ovf);
		} /* cvtgw */

		case 0x14a: {
			int ovf;
			int32_t r = vfp_to_long_ovf(vfp_op_g(&ops[0]), 0, &ovf);

			return cvt_store_int(&ops[1], TYPL, r, ovf);
		} /* cvtgl  */

		case 0x14b: {
			int ovf;
			int32_t r = vfp_to_long_ovf(vfp_op_g(&ops[0]), 1, &ovf);

			return cvt_store_int(&ops[1], TYPL, r, ovf);
		}	      /* cvtrgl */

		case 0x14f: { /* acbg limit,add,index.m,disp -- add then compare-and-branch */
			Vfp lim = vfp_op_g(&ops[0]), add = vfp_op_g(&ops[1]), idx = vfp_op_g(&ops[2]);

			idx = vfp_add(idx, add, VAXFP_FBITS_G);
			vfp_store_g(&ops[2], idx);

			if (add.sign ? vfp_cmp(idx, lim) >= 0 : vfp_cmp(idx, lim) <= 0)
				R[15] = ops[3].addr;

			return 1;
		}

		case 0x155: { /* polyg x, degree, tbl -> r0:r1 (Horner, like polyd) */
			Vfp x = vfp_op_g(&ops[0]), acc = vfp_zero();
			int deg = ops[1].val & 0xffff, k;

			if (deg > 31) { /* POLY degree is limited to 31 */
				RESERVED_OPERAND("POLY degree > 31");
				return 1;
			}
			uint32_t tbl = ops[2].addr, lo, hi;

			for (k = 0; k <= deg; k++) {
				Vfp c = vfp_unpack_g(r32(tbl + k * 8), r32(tbl + k * 8 + 4));

				acc = vfp_add(vfp_mul(acc, x, VAXFP_FBITS_G), c, VAXFP_FBITS_G);
			}

			vfp_pack_g(acc, &lo, &hi);
			R[0] = lo;
			R[1] = hi;
			R[2] = 0;
			R[3] = tbl;
			vfp_setcc(acc);
			return 1;
		}

		case 0x154: { /* emodg mulr, mulrx.rw, muld, int.wl, fract.wg */
			Vfp mulr = vfp_op_g(&ops[0]), muld = vfp_op_g(&ops[2]);
			Vfp prod, fp;
			int32_t ip;
			int iovf;

			/* mulrx widens the multiplier by 11 low-order fraction bits;
			 * the product is formed unrounded (see emodf/emodd above) */
			mulr = vfp_extend(mulr, ops[1].val, 11, 11);
			prod = vfp_mul(mulr, muld, 63);
			ip = vfp_to_long_ovf(prod, 0, &iovf);
			fp = vfp_sub(prod, vfp_from_long(ip), VAXFP_FBITS_G);

			if (!ResOpFault) /* a fault must leave the integer destination untouched */
				store_opnd(&ops[3], TYPL, (uint32_t)ip);
			vfp_store_g(&ops[4], fp);
			CC_V = iovf;
			return 1;
		}

		/* ---- H_floating (128-bit) + octaword move/clear ---- */

		case 0x160:
			return hfp_store(&ops[1], hfp_add(hfp_op(&ops[1]), hfp_op(&ops[0]))); /* addh2 */

		case 0x161:
			return hfp_store(&ops[2], hfp_add(hfp_op(&ops[0]), hfp_op(&ops[1]))); /* addh3 */

		case 0x162:
			return hfp_store(&ops[1], hfp_sub(hfp_op(&ops[1]), hfp_op(&ops[0]))); /* subh2 */

		case 0x163:
			return hfp_store(&ops[2], hfp_sub(hfp_op(&ops[1]), hfp_op(&ops[0]))); /* subh3 */

		case 0x164:
			return hfp_store(&ops[1], hfp_mul(hfp_op(&ops[1]), hfp_op(&ops[0]))); /* mulh2 */

		case 0x165:
			return hfp_store(&ops[2], hfp_mul(hfp_op(&ops[0]), hfp_op(&ops[1]))); /* mulh3 */

		case 0x166:
			return hfp_store(&ops[1], hdiv(hfp_op(&ops[1]), hfp_op(&ops[0]))); /* divh2 */

		case 0x167:
			return hfp_store(&ops[2], hdiv(hfp_op(&ops[1]), hfp_op(&ops[0]))); /* divh3 */

		case 0x170: { /* movh -- MOV preserves C */
			int savec = CC_C, rc = hfp_store(&ops[1], hfp_op(&ops[0]));

			CC_C = savec;
			return rc;
		}

		case 0x172:
			return hfp_store(&ops[1], hfp_neg(hfp_op(&ops[0]))); /* mnegh */

		case 0x173:
			hfp_setcc(hfp_op(&ops[0]));
			return 1; /* tsth  */

		case 0x171: {
			int c = hfp_cmp(hfp_op(&ops[0]), hfp_op(&ops[1])); /* cmph  */

			CC_N = c < 0;
			CC_Z = c == 0;
			CC_V = 0;
			CC_C = 0;
			return 1;
		}

		case 0x17c:
			store_opnd_o(&ops[0], 0, 0, 0, 0);
			CC_N = 0;
			CC_Z = 1;
			CC_V = 0;
			CC_C = 0;
			return 1; /* clrh/clro */

		case 0x17e:
			store_opnd(&ops[1], TYPL, ops[0].addr); /* movah/movao */
			CC_N = ((int32_t)ops[0].addr < 0);
			CC_Z = (ops[0].addr == 0);
			CC_V = 0;
			return 1;

		case 0x17f:
			R[SP] -= 4;
			w32(R[SP], ops[0].addr); /* pushah/pushao */
			CC_N = ((int32_t)ops[0].addr < 0);
			CC_Z = (ops[0].addr == 0);
			CC_V = 0;
			return 1;

		case 0x17d: { /* movo: raw octaword (16-byte) move */
			uint32_t a = ops[0].val, b = ops[0].val2, c = ops[0].val3, d = ops[0].val4;

			store_opnd_o(&ops[1], a, b, c, d);
			CC_N = ((int32_t)d < 0);
			CC_Z = (!a && !b && !c && !d);
			CC_V = 0;
			CC_C = 0;
			return 1;
		}

		case 0x16c:
			return hfp_store(&ops[1], hfp_from_long((int8_t)ops[0].val)); /* cvtbh */

		case 0x16d:
			return hfp_store(&ops[1], hfp_from_long((int16_t)ops[0].val)); /* cvtwh */

		case 0x16e:
			return hfp_store(&ops[1], hfp_from_long((int32_t)ops[0].val)); /* cvtlh */

		case 0x168: {
			int ovf;
			int32_t r = hfp_to_long_ovf(hfp_op(&ops[0]), 0, &ovf);

			return cvt_store_int(&ops[1], TYPB, r, ovf);
		} /* cvthb */

		case 0x169: {
			int ovf;
			int32_t r = hfp_to_long_ovf(hfp_op(&ops[0]), 0, &ovf);

			return cvt_store_int(&ops[1], TYPW, r, ovf);
		} /* cvthw */

		case 0x16a: {
			int ovf;
			int32_t r = hfp_to_long_ovf(hfp_op(&ops[0]), 0, &ovf);

			return cvt_store_int(&ops[1], TYPL, r, ovf);
		} /* cvthl  */

		case 0x16b: {
			int ovf;
			int32_t r = hfp_to_long_ovf(hfp_op(&ops[0]), 1, &ovf);

			return cvt_store_int(&ops[1], TYPL, r, ovf);
		} /* cvtrhl */

		case 0x198:
			return hfp_store(&ops[1], vfp_to_hfp(vfp_op(&ops[0], 0))); /* cvtfh */

		case 0x132:
			return hfp_store(&ops[1], vfp_to_hfp(vfp_op(&ops[0], 1))); /* cvtdh */

		case 0x156:
			return hfp_store(&ops[1], vfp_to_hfp(vfp_op_g(&ops[0]))); /* cvtgh */

		case 0x1f6:
			return vfp_store(&ops[1], vfp_round_to(hfp_to_vfp(hfp_op(&ops[0])), VAXFP_FBITS_F), 0); /* cvthf */

		case 0x1f7:
			return vfp_store(&ops[1], vfp_round_to(hfp_to_vfp(hfp_op(&ops[0])), VAXFP_FBITS_D), 1); /* cvthd */

		case 0x176:
			return vfp_store_g(&ops[1], vfp_round_to(hfp_to_vfp(hfp_op(&ops[0])), VAXFP_FBITS_G)); /* cvthg */

		case 0x16f: {										       /* acbh limit,add,index.m,disp */
			Hfp lim = hfp_op(&ops[0]), add = hfp_op(&ops[1]), idx = hfp_op(&ops[2]);

			idx = hfp_add(idx, add);
			hfp_store(&ops[2], idx);

			if (add.sign ? hfp_cmp(idx, lim) >= 0 : hfp_cmp(idx, lim) <= 0)
				R[15] = ops[3].addr;

			return 1;
		}

		case 0x175: { /* polyh x, degree, tbl -> r0:r3 */
			Hfp x = hfp_op(&ops[0]), acc = hfp_zero();
			int deg = ops[1].val & 0xffff, k;

			if (deg > 31) { /* POLY degree is limited to 31 */
				RESERVED_OPERAND("POLY degree > 31");
				return 1;
			}
			uint32_t tbl = ops[2].addr, a, b, c, d;

			for (k = 0; k <= deg; k++) {
				Hfp cf = hfp_unpack(r32(tbl + k * 16), r32(tbl + k * 16 + 4), r32(tbl + k * 16 + 8), r32(tbl + k * 16 + 12));

				acc = hfp_add(hfp_mul(acc, x), cf);
			}

			hfp_pack(acc, &a, &b, &c, &d);
			R[0] = a;
			R[1] = b;
			R[2] = c;
			R[3] = d;
			R[4] = 0;
			R[5] = tbl;
			hfp_setcc(acc);
			return 1;
		}

		case 0x174: { /* emodh mulr,mulrx.rw,muld,int.wl,fract.wh */
			Hfp mulr = hfp_op(&ops[0]), muld = hfp_op(&ops[2]), prod, fp;
			int32_t ip;
			int iovf;

			/* mulrx widens the multiplier by 15 low-order fraction bits */
			mulr = hfp_extend(mulr, ops[1].val, 15, 15);
			prod = hfp_mul(mulr, muld);
			ip = hfp_to_long_ovf(prod, 0, &iovf);
			fp = hfp_sub(prod, hfp_from_long(ip));

			if (!ResOpFault) /* a fault must leave the integer destination untouched */
				store_opnd(&ops[3], TYPL, (uint32_t)ip);
			hfp_store(&ops[4], fp);
			CC_V = iovf;
			return 1;
		}
	}
	return 0;
}

/* ---- VAX Vector Architecture (VAX 6000-400 / 9000) -------------------------
 * 16 vector registers V0-V15, each 64 elements x 64 bits; VLR (7-bit length),
 * VMR (64-bit mask, one bit per element), VCR (7-bit count).  All ops ride the
 * 0xFD escape (opcode 0x1xx; see as/instrs.esc).  The Va/Vb/Vc register numbers
 * and the mask/exception flags are packed into a 16-bit VECTOR CONTROL WORD --
 * a normal read operand (ops[0]): <15>MOE <14>MTF <13>MI/EXC <12>0 <11:8>Va
 * <7:4>Vb <3:0>Vc.  Semantics per the VSI VAX MACRO & Instruction Set Ref, Ch10:
 * VV = Va OP Vb -> Vc; VS = scalar OP Vb -> Vc; masked so only elements i<VLR
 * with VMR<i> matching MTF (when MOE=1) are written.  Float uses vaxfp softfloat.
 */

uint64_t Vreg[16][64]; /* [register][element] */
int Vlr = 0;	       /* vector length register (0..64) */
uint64_t Vmr = 0;      /* vector mask register (bit i = element i) */
int Vcr = 0;	       /* vector count register */

/* ---- vector arithmetic exceptions -------------------------------------- *
 * The vector processor runs AHEAD of the scalar one, so it cannot fault the
 * instruction that issued an operation -- by the time an element divides by
 * zero the scalar side is somewhere else.  The architecture (VAX MACRO and
 * Instruction Set Reference, ch.10) therefore separates recording from
 * reporting, and this models both halves:
 *
 *   RECORD   The Vector Arithmetic Exception Register, IPR 0x91.  One
 *            longword: <15:0> is a condition summary in which each BIT is one
 *            exception type -- several can be set at once, which is why there
 *            is no priority order here -- and <16+n> says vector register Vn
 *            received a default result.  Table 10.4.
 *
 *   REPORT   An arithmetic exception makes the vector processor DISABLE
 *            itself: VPSR<AEX> set, VPSR<VEN> cleared (10.6.3).  The next
 *            vector instruction the scalar processor issues -- any of them,
 *            MFVP and MTVP included -- then takes a vector-processor-disabled
 *            FAULT.  That is the point at which software finds out.
 *
 * VAER and VPSR are internal processor registers reached with MFPR/MTPR, which
 * is privileged, so a user-mode program cannot read them: on real hardware the
 * KERNEL fields the disabled fault, reads VAER and reports to the process.
 * apsim is the kernel, so that is what happens here -- the fault becomes SIGFPE
 * with the si_code the condition implies, and the vector processor is re-enabled
 * so the faulting instruction proceeds when the handler returns.
 */

#define VAER_UND (1u << 0) /* floating underflow	  (enabled by cntrl<EXC>) */
#define VAER_DIV (1u << 1) /* floating divide by zero			    */
#define VAER_RSV (1u << 2) /* floating reserved operand			    */
#define VAER_OVF (1u << 3) /* floating overflow				    */
#define VAER_IOV (1u << 5) /* integer overflow	  (enabled by cntrl<EXC>) */

static uint32_t Vaer;	 /* IPR 0x91 */
static int Vpsr_ven = 1; /* VPSR<0> vector processor enabled.  VPSR<AEX> is not
			  * kept separately: the architecture sets it when the
			  * processor disables ITSELF for an arithmetic exception,
			  * and here that is the only thing that ever disables it
			  * -- there are no hardware errors to model, and software
			  * disabling means MTPR, which is privileged and faults.
			  * So VEN clear implies AEX set, and a second flag would
			  * be state nothing can distinguish. */

static void
vec_aex(int vc, uint32_t cond)
{
	Vaer |= cond | (1u << (16 + (vc & 0xf)));
	Vpsr_ven = 0; /* 10.6.3: the vector processor disables itself */
}

/* The default result written into the destination element.  Not a bare
 * reserved operand: the architecture encodes the exception type into it
 * (Figure 10.13, Table 10.16), so the element itself says which exception
 * produced it -- sign <15> = 1, exponent zero, ETYPE in <3:0>, and the ETYPE
 * bits are the same four as the low bits of the condition summary.  Any
 * ordinary floating instruction that later reads the element still faults with
 * a reserved operand, so the failure stays loud; this only adds why.
 */

static uint64_t
vec_default_result(uint32_t cond)
{
	return 0x8000u | (cond & 0xf);
}

static Vfp
vec_unpack(uint64_t e, int dt) /* dt: 1=G,2=F,3=D */
{
	if (dt == 2)
		return vfp_unpack_f((uint32_t)e);

	if (dt == 1)
		return vfp_unpack_g((uint32_t)e, (uint32_t)(e >> 32));

	return vfp_unpack_d((uint32_t)e, (uint32_t)(e >> 32));
}

/* *ovf: +1 the result was too large for the format, -1 too small.  Same
 * contract as the scalar pack (vaxfp.h); the vector unit needs it to record an
 * overflow or underflow rather than to fault. */

static uint64_t
vec_pack_ovf(Vfp v, int dt, int *ovf)
{
	uint32_t lo, hi;

	if (dt == 2)
		return vfp_pack_f_ovf(v, ovf);

	if (dt == 1)
		vfp_pack_g_ovf(v, &lo, &hi, ovf);
	else
		vfp_pack_d_ovf(v, &lo, &hi, ovf);

	return (uint64_t)lo | ((uint64_t)hi << 32);
}

static uint64_t
vec_pack(Vfp v, int dt)
{
	int ovf;

	return vec_pack_ovf(v, dt, &ovf);
}

static int
vec_fbits(int dt)
{
	return dt == 2 ? VAXFP_FBITS_F : dt == 1 ? VAXFP_FBITS_G
						 : VAXFP_FBITS_D;
}

static int
vec_dispatch(int op, struct opnd *ops)
{
	int byte = op & 0xff, i;

	/* Vector processor disabled fault (10.6.3).  An arithmetic exception
	 * disabled the processor at some earlier instruction; this is the next
	 * one the scalar processor tried to issue -- MFVP and MTVP included --
	 * and it is where software finds out.
	 *
	 * On real hardware the fault goes to the kernel, which reads VAER over
	 * MFPR (privileged, so the faulting program never sees the register
	 * itself), reports the arithmetic exception to the process and re-enables
	 * the vector processor.  apsim IS the kernel, so all of that happens
	 * here.  A FAULT, not a trap: the PC stays on this instruction, so it
	 * runs for real once the handler returns -- which is the behaviour a
	 * program that fixes up and continues depends on.
	 *
	 * The signal carries one condition even though VAER can hold several,
	 * because si_code is one value.  Ordered by how much it changes what a
	 * program should do about it.
	 */
	if (!Vpsr_ven) {
		int code = (Vaer & VAER_RSV)   ? G_FPE_FLTINV
			   : (Vaer & VAER_DIV) ? G_FPE_FLTDIV
			   : (Vaer & VAER_OVF) ? G_FPE_FLTOVF
			   : (Vaer & VAER_IOV) ? G_FPE_INTOVF
					       : G_FPE_FLTUND;

		Vaer = 0;
		Vpsr_ven = 1;
		RAISE_INSN_FAULT(8, code, "vector arithmetic exception");
		return 1;
	}

	/* ---- processor-register moves + sync (no control word) ----
	 * MTVP/MFVP regnum codes are an apsim convention (0=VLR,1=VMRLO,2=VMRHI,
	 * 3=VCR); the real VMS codes live in a manual figure and only matter for
	 * running genuine VMS vector binaries, which is out of scope.
	 */

	if (byte == 0xa9) { /* mtvp regnum.rw, src.rl */
		int reg = ops[0].val & 0xffff;
		uint32_t v = ops[1].val;

		switch (reg) {
			case 0:
				Vlr = v > 64 ? 64 : (int)(v & 0x7f);
				break;
			case 1:
				Vmr = (Vmr & ~0xffffffffULL) | v;
				break;
			case 2:
				Vmr = (Vmr & 0xffffffffULL) | ((uint64_t)v << 32);
				break;
			case 3:
				Vcr = v & 0x7f;
				break;
		}

		return 1;
	}

	if (byte == 0x31) { /* mfvp regnum.rw, dst.wl */
		int reg = ops[0].val & 0xffff;
		uint32_t v = 0;

		switch (reg) {
			case 0:
				v = Vlr;
				break;
			case 1:
				v = (uint32_t)Vmr;
				break;
			case 2:
				v = (uint32_t)(Vmr >> 32);
				break;
			case 3:
				v = Vcr;
				break;
		}

		store_opnd(&ops[1], TYPL, v);
		return 1;
	}

	if (byte == 0xa8)
		return 1; /* vsync: orders vector MEMORY access (10.7.2), which an
			   * in-order single-threaded simulator gives for free.  It
			   * is not where arithmetic exceptions are reported -- that
			   * is the disabled fault at the top of this function. */

	/* everything else: ops[0] = 16-bit vector control word */
	int cw = ops[0].val & 0xffff;
	int Vc = cw & 0xf, Vb = (cw >> 4) & 0xf, Va = (cw >> 8) & 0xf;
	int moe = (cw >> 15) & 1, mtf = (cw >> 14) & 1;

#define VECON(i) (!moe || (((Vmr >> (i)) & 1) == (unsigned)mtf))

	/* memory: strided load/store (base+ i*stride) and gather/scatter (base+Vb[i]) */
	if (byte == 0x34 || byte == 0x36 || byte == 0x9c || byte == 0x9e) { /* vldl/vldq/vstl/vstq */
		uint32_t base = ops[1].addr;
		int32_t stride = (int32_t)ops[2].val;
		int isq = (byte == 0x36 || byte == 0x9e), isst = (byte == 0x9c || byte == 0x9e);

		for (i = 0; i < Vlr; i++) {
			if (!VECON(i))
				continue;

			uint32_t a = base + (uint32_t)(i * stride);

			if (isst) {
				w32(a, (uint32_t)Vreg[Vc][i]);

				if (isq)
					w32(a + 4, (uint32_t)(Vreg[Vc][i] >> 32));
			}
			else {
				uint64_t e = r32(a);

				if (isq)
					e |= ((uint64_t)r32(a + 4) << 32);

				Vreg[Vc][i] = e;
			}
		}

		return 1;
	}

	if (byte == 0x35 || byte == 0x37 || byte == 0x9d || byte == 0x9f) { /* vgathl/vgathq/vscatl/vscatq */
		uint32_t base = ops[1].addr;
		int isq = (byte == 0x37 || byte == 0x9f), issc = (byte == 0x9d || byte == 0x9f);

		for (i = 0; i < Vlr; i++) {
			if (!VECON(i))
				continue;

			uint32_t a = base + (uint32_t)Vreg[Vb][i];

			if (issc) {
				w32(a, (uint32_t)Vreg[Vc][i]);

				if (isq)
					w32(a + 4, (uint32_t)(Vreg[Vc][i] >> 32));
			}
			else {
				uint64_t e = r32(a);

				if (isq)
					e |= ((uint64_t)r32(a + 4) << 32);

				Vreg[Vc][i] = e;
			}
		}

		return 1;
	}

	/* iota: masked-compressed index*stride vector, count -> VCR */
	if (byte == 0xed) {
		int32_t stride = (int32_t)ops[1].val;
		int j = 0;

		for (i = 0; i < Vlr; i++)

			if ((int)((Vmr >> i) & 1) == mtf)
				Vreg[Vc][j++] = (uint32_t)(i * stride);

		Vcr = j;
		return 1;
	}

	/* merge: enabled elements take Va/scalar, others take Vb */
	if (byte == 0xee || byte == 0xef) {
		int vs = (byte == 0xef);
		uint64_t sc = vs ? (uint64_t)ops[1].val : 0;

		for (i = 0; i < Vlr; i++) {
			int en = ((int)((Vmr >> i) & 1) == mtf);

			Vreg[Vc][i] = en ? (vs ? sc : Vreg[Va][i]) : Vreg[Vb][i];
		}

		return 1;
	}

	if (byte == 0xec) { /* vvcvt cw -- Vc[i] = convert(Vb[i]), element-wise
			     *
			     * A unary operation, so the control word's Va nibble
			     * carries the convert function (Table 10.6).  The
			     * codes below are the architecture's, from the VVCVT
			     * description in ch.10:
			     *
			     *  0001 CVTLF   0010 CVTLD   0011 CVTLG
			     *  0100 CVTFL   0101 CVTRFL  0110 CVTFD  0111 CVTFG
			     *  1000 CVTDL   1001 CVTDF   1010 CVTRDL
			     *  1100 CVTGL   1101 CVTGF   1111 CVTRGL
			     *  0000, 1011, 1110 reserved
			     *
			     * dt 0 means longword here, matching the arithmetic
			     * decode's (byte>>1)&3.  A reserved code produces
			     * UNPREDICTABLE results by definition, so writing
			     * nothing is as good an answer as any, and is the one
			     * that cannot quietly corrupt a register.
			     */
		static const struct {
			signed char sdt, ddt, round;
		} cvt[16] = {
			[0x1] = { 0, 2, 1 }, /* CVTLF  rounded   */
			[0x2] = { 0, 3, 0 }, /* CVTLD  exact     */
			[0x3] = { 0, 1, 0 }, /* CVTLG  exact     */
			[0x4] = { 2, 0, 0 }, /* CVTFL  truncated */
			[0x5] = { 2, 0, 1 }, /* CVTRFL rounded   */
			[0x6] = { 2, 3, 0 }, /* CVTFD  exact     */
			[0x7] = { 2, 1, 0 }, /* CVTFG  exact     */
			[0x8] = { 3, 0, 0 }, /* CVTDL  truncated */
			[0x9] = { 3, 2, 1 }, /* CVTDF  rounded   */
			[0xa] = { 3, 0, 1 }, /* CVTRDL rounded   */
			[0xc] = { 1, 0, 0 }, /* CVTGL  truncated */
			[0xd] = { 1, 2, 1 }, /* CVTGF  rounded   */
			[0xf] = { 1, 0, 1 }, /* CVTRGL rounded   */
		};
		int fn = Va;

		if (!cvt[fn].sdt && !cvt[fn].ddt) /* 0000, 1011, 1110: reserved */
			return 1;

		for (i = 0; i < Vlr; i++) {
			if (!VECON(i))
				continue;

			uint64_t b = Vreg[Vb][i];
			int sdt = cvt[fn].sdt, ddt = cvt[fn].ddt, ovf;

			if (sdt == 0) /* longword -> floating */
				Vreg[Vc][i] = vec_pack(vfp_from_long((int32_t)b), ddt);
			else if (ddt == 0) /* floating -> longword */
				Vreg[Vc][i] = (uint32_t)vfp_to_long_ovf(vec_unpack(b, sdt),
									cvt[fn].round, &ovf);
			else /* floating -> floating: vec_pack re-rounds to the
			      * destination format's fraction width */
				Vreg[Vc][i] = vec_pack(vec_unpack(b, sdt), ddt);
		}

		return 1;
	}

	int exc = (cw >> 13) & 1; /* control word <13> EXC: enable the two
				   * exceptions that are optional on the scalar
				   * side too -- floating underflow and integer
				   * overflow.  The unconditional ones (reserved
				   * operand, divide by zero, floating overflow)
				   * are recorded whether it is set or not. */
	int vs = byte & 1;	  /* odd opcode = vector-scalar */
	int dt = (byte >> 1) & 3; /* 0=L,1=G,2=F,3=D */
	int grp = byte & 0xf8;	  /* operation group: 80 add,88 sub,a0 mul,a8 div,c0 cmp */
	uint64_t sc = vs ? ((dt == 0 || dt == 2) ? (uint64_t)ops[1].val
						 : ((uint64_t)ops[1].val | ((uint64_t)ops[1].val2 << 32)))
			 : 0;

	/* compare: set VMR<i> from the relation.  The condition is cntrl<2:0>
	 * (the VCMP description, ch.10): 0 GTR, 1 EQL, 2 LSS, 4 LEQ, 5 NEQ,
	 * 6 GEQ.  3 and 7 are reserved and produce UNPREDICTABLE results.
	 */

	if (grp == 0xc0) {
		int fn = cw & 7;

		for (i = 0; i < Vlr; i++) {
			if (!VECON(i))
				continue;

			uint64_t a = vs ? sc : Vreg[Va][i], b = Vreg[Vb][i];
			int rel, t;

			if (dt == 0) {
				int32_t x = (int32_t)a, y = (int32_t)b;

				rel = x < y ? -1 : x > y ? 1
							 : 0;
			}
			else
				rel = vfp_cmp(vec_unpack(a, dt), vec_unpack(b, dt));

			switch (fn) {
				case 0:
					t = rel > 0;
					break; /* GTR */
				case 1:
					t = rel == 0;
					break; /* EQL */
				case 2:
					t = rel < 0;
					break; /* LSS */
				case 4:
					t = rel <= 0;
					break; /* LEQ */
				case 5:
					t = rel != 0;
					break; /* NEQ */
				case 6:
					t = rel >= 0;
					break; /* GEQ */
				default:
					t = 0;
					break; /* 3 and 7 are reserved */
			}

			if (t)
				Vmr |= (1ULL << i);
			else
				Vmr &= ~(1ULL << i);
		}

		return 1;
	}

	/* arithmetic + logical/shift, element-wise under mask */
	for (i = 0; i < Vlr; i++) {
		if (!VECON(i))
			continue;

		uint64_t a = vs ? sc : Vreg[Va][i], b = Vreg[Vb][i], r;

		if (byte >= 0xc8) { /* longword logical/shift: bis/bic/xor/srl/sll.
				     * These are always longword -- the (byte>>1)&3
				     * "dt" is NOT a data type here (bit 2 selects
				     * bis vs bic and srl vs sll), so it must not gate
				     * this path.  It previously read as F for bic
				     * (0xcc) and sll (0xe4), dropping them into the
				     * float-divide branch below.
				     */
			uint32_t x = (uint32_t)a, y = (uint32_t)b, z;

			switch (byte & 0xfe) {
				case 0xc8:
					z = x | y;
					break; /* bis */
				case 0xcc:
					z = y & ~x;
					break; /* bic: Vb AND NOT Va */
				case 0xe8:
					z = x ^ y;
					break; /* xor */
				case 0xe0:
					z = x >> (y & 31);
					break; /* srl */
				case 0xe4:
					z = x << (y & 31);
					break; /* sll */
				default:
					z = 0;
					break;
			}

			r = (uint64_t)z | (b & 0xffffffff00000000ULL); /* Vb<63:32> passthrough */
		}
		else if (dt == 0) { /* longword integer add/sub/mul */
			uint32_t x = (uint32_t)a, y = (uint32_t)b, z;
			int64_t wide = grp == 0x80 ? (int64_t)(int32_t)x + (int32_t)y
				       : grp == 0x88
					       ? (int64_t)(int32_t)x - (int32_t)y
					       : (int64_t)(int32_t)x * (int32_t)y;

			z = grp == 0x80 ? x + y : grp == 0x88 ? x - y
							      : x * y; /* add/sub/mul */

			/* Integer overflow is enable-gated, exactly as the scalar
			 * unit's is by PSW<IV>; here the enable is per
			 * instruction, in the control word. */
			if (exc && wide != (int64_t)(int32_t)z)
				vec_aex(Vc, VAER_IOV); /* the low 32 bits of the
							* true result are stored
							* either way (10.12) */

			r = (uint64_t)z;
		}
		else { /* F/D/G float add/sub/mul/div */
			Vfp fa = vec_unpack(a, dt), fb = vec_unpack(b, dt), fr;
			int fbn = vec_fbits(dt), ovf;

			/* Recorded before the operation, because afterwards the
			 * reserved operand and the divide-by-zero are
			 * indistinguishable: vfp_div has no channel to report a
			 * zero divisor and returns the reserved-operand pattern
			 * for it, which is the right VALUE to leave in the
			 * element but loses which of the two happened. */
			uint32_t cond = 0;

			if (fa.cls == VFP_ROP || fb.cls == VFP_ROP)
				cond |= VAER_RSV;

			if (grp == 0xa8 && fb.cls == VFP_ZERO)
				cond |= VAER_DIV; /* 10.13.1: dividing a reserved
						   * operand by zero may set BOTH,
						   * which is why these accumulate
						   * rather than choose */

			fr = grp == 0x80 ? vfp_add(fa, fb, fbn) : grp == 0x88 ? vfp_sub(fa, fb, fbn)
							  : grp == 0xa0	      ? vfp_mul(fa, fb, fbn)
									      : vfp_div(fa, fb, fbn);
			r = vec_pack_ovf(fr, dt, &ovf);

			if (ovf > 0)
				cond |= VAER_OVF;
			else if (ovf < 0) {
				/* Underflow is the one floating condition cntrl<EXC>
				 * gates.  Suppressed, a zero result is written and
				 * nothing else happens -- vec_pack_ovf already
				 * produced that zero. */
				if (exc)
					cond |= VAER_UND;
			}

			if (cond) {
				vec_aex(Vc, cond);
				r = vec_default_result(cond);
			}
		}

		Vreg[Vc][i] = r;
	}

	return 1;
#undef VECON
}

int
fp_dispatch(int op, struct opnd *ops, int type)
{
	if (op & 0x100) {
		int b = op & 0xff; /* vector ops share the 0xFD escape with G/H; route by byte */

		if (b == 0x31 || (b >= 0x34 && b <= 0x37) || (b >= 0x80 && b <= 0x8f) || (b >= 0x9c && b <= 0x9f) ||

		    (b >= 0xa0 && b <= 0xaf) || (b >= 0xc0 && b <= 0xef))
			return vec_dispatch(op, ops);
		return fp_dispatch_gh(op, ops); /* 0xFD-escape G/H_floating */
	}

	switch (op) {
		case 0x40:
		case 0x60: /* addf2/addd2 */
		case 0x41:
		case 0x61: /* addf3/addd3 */
		case 0x42:
		case 0x62: /* subf2/subd2 */
		case 0x43:
		case 0x63: /* subf3/subd3 */
		case 0x44:
		case 0x64: /* mulf2/muld2 */
		case 0x45:
		case 0x65: /* mulf3/muld3 */
		case 0x46:
		case 0x66: /* divf2/divd2 */
		case 0x47:
		case 0x67: /* divf3/divd3 */
		case 0x50:
		case 0x70: /* movf/movd */
		case 0x51:
		case 0x71: /* cmpf/cmpd */
		case 0x52:
		case 0x72: /* mnegf/mnegd */
		case 0x53:
		case 0x73: /* tstf/tstd */
		case 0x76: /* cvtdf */
		case 0x56: /* cvtfd */
			break;

		case 0x4f:
		case 0x6f: { /* acbf/acbd  limit,add,index.m,disp.bw (soft) */
			int isd = (op & 0x20) != 0, fb = isd ? VAXFP_FBITS_D : VAXFP_FBITS_F;
			Vfp lim = vfp_op(&ops[0], isd), add = vfp_op(&ops[1], isd), idx = vfp_op(&ops[2], isd);

			idx = vfp_add(idx, add, fb);
			vfp_store(&ops[2], idx, isd);

			if (add.sign ? vfp_cmp(idx, lim) >= 0 : vfp_cmp(idx, lim) <= 0)
				R[15] = ops[3].addr;

			return 1;
		}

		case 0x4a:
		case 0x4b: /* cvtfl/cvtrfl: F -> long (soft) */
		{
			int ovf;
			int32_t r = vfp_to_long_ovf(vfp_op(&ops[0], 0), op == 0x4b, &ovf);

			return cvt_store_int(&ops[1], TYPL, r, ovf);
		}

		case 0x6a:
		case 0x6b: /* cvtdl/cvtrdl: D -> long (soft) */
		{
			int ovf;
			int32_t r = vfp_to_long_ovf(vfp_op(&ops[0], 1), op == 0x6b, &ovf);

			return cvt_store_int(&ops[1], TYPL, r, ovf);
		}

		case 0x4c: /* cvtbf: byte -> F */
			return vfp_store(&ops[1], vfp_from_long((int8_t)ops[0].val), 0);

		case 0x4d: /* cvtwf: word -> F */
			return vfp_store(&ops[1], vfp_from_long((int16_t)ops[0].val), 0);

		case 0x4e: /* cvtlf: long -> F (bit-exact, rounds if >23 sig bits) */
			return vfp_store(&ops[1], vfp_from_long((int32_t)ops[0].val), 0);

		case 0x6c: /* cvtbd: byte -> D */
			return vfp_store(&ops[1], vfp_from_long((int8_t)ops[0].val), 1);

		case 0x6d: /* cvtwd: word -> D */
			return vfp_store(&ops[1], vfp_from_long((int16_t)ops[0].val), 1);

		case 0x6e: /* cvtld: long -> D (bit-exact) */
			return vfp_store(&ops[1], vfp_from_long((int32_t)ops[0].val), 1);

		case 0x48: /* cvtfb: F -> byte (soft) */
		{
			int ovf;
			int32_t r = vfp_to_long_ovf(vfp_op(&ops[0], 0), 0, &ovf);

			return cvt_store_int(&ops[1], TYPB, r, ovf);
		}

		case 0x49: /* cvtfw: F -> word (soft) */
		{
			int ovf;
			int32_t r = vfp_to_long_ovf(vfp_op(&ops[0], 0), 0, &ovf);

			return cvt_store_int(&ops[1], TYPW, r, ovf);
		}

		case 0x68: /* cvtdb: D -> byte (soft) */
		{
			int ovf;
			int32_t r = vfp_to_long_ovf(vfp_op(&ops[0], 1), 0, &ovf);

			return cvt_store_int(&ops[1], TYPB, r, ovf);
		}

		case 0x69: /* cvtdw: D -> word (soft) */
		{
			int ovf;
			int32_t r = vfp_to_long_ovf(vfp_op(&ops[0], 1), 0, &ovf);

			return cvt_store_int(&ops[1], TYPW, r, ovf);
		}

		case 0x54:
		case 0x74: { /* emodf/emodd: extended multiply, split int/fract (soft) */
			int isd = (op & 0x20) != 0, fb = isd ? VAXFP_FBITS_D : VAXFP_FBITS_F;
			Vfp mulr = vfp_op(&ops[0], isd), muld = vfp_op(&ops[2], isd);
			Vfp prod, fp;
			int32_t ip;
			int iovf;

			/* mulrx widens the multiplier by 8 low-order fraction bits.
			 * The product is formed at FULL internal precision (fbits 63 =
			 * no rounding) rather than rounded to the destination format
			 * first: EMOD exists to split an exact product into integer and
			 * fraction, and rounding beforehand discards exactly the low
			 * bits the extension contributes.  The fraction rounds to the
			 * destination format when it is stored, as it should. */
			mulr = vfp_extend(mulr, ops[1].val, 8, isd ? 8 : 40);
			prod = vfp_mul(mulr, muld, 63);
			ip = vfp_to_long_ovf(prod, 0, &iovf);
			if (iovf) {
				/* The integer part does not fit a longword, so `ip' is
				 * only its low 32 bits -- prod - ip would be a bogus
				 * fraction.  The TRUE fraction is still well defined:
				 * clear the fractional bits of the significand to get
				 * the exact integer part, and subtract that.  modf(3)'s
				 * overflow path (integer = number - fraction) depends on
				 * this to recover the full >2^31 integer. */
				int sh = -prod.exp; /* value = sig * 2^(-sh) */
				if (sh <= 0) {
					fp = vfp_zero(); /* already integral */
				} else {
					Vfp ipart = prod; /* sh < 64 here (|value| >= 2^31) */
					ipart.sig = prod.sig & ~(((uint64_t)1 << sh) - 1);
					fp = vfp_sub(prod, ipart, fb);
				}
			} else {
				fp = vfp_sub(prod, vfp_from_long(ip), fb);
			}

			if (!ResOpFault) /* a fault must leave the integer destination untouched */
				store_opnd(&ops[3], TYPL, (uint32_t)ip);
			vfp_store(&ops[4], fp, isd);
			CC_V = iovf; /* integer part did not fit a longword */
			return 1;
		}

		case 0x55:
		case 0x75: { /* polyf/polyd: Horner, result -> r0(:r1) (soft) */
			int isd = (op & 0x20) != 0, step = isd ? 8 : 4, fb = isd ? VAXFP_FBITS_D : VAXFP_FBITS_F, k;
			int degree = ops[1].val & 0xffff;

			if (degree > 31) { /* POLY degree is limited to 31 */
				RESERVED_OPERAND("POLY degree > 31");
				return 1;
			}
			uint32_t tbl = ops[2].addr;
			Vfp x = vfp_op(&ops[0], isd), acc = vfp_zero();

			for (k = 0; k <= degree; k++) {
				Vfp c = isd ? vfp_unpack_d(r32(tbl + k * step), r32(tbl + k * step + 4)) : vfp_unpack_f(r32(tbl + k * step));

				acc = vfp_add(vfp_mul(acc, x, fb), c, fb);
			}

			if (isd) {
				uint32_t lo, hi;

				vfp_pack_d(acc, &lo, &hi);
				R[0] = lo;
				R[1] = hi;
			}
			else
				R[0] = vfp_pack_f(acc);

			R[2] = 0;
			R[3] = tbl;
			vfp_setcc(acc);
			return 1;
		}

		default:
			return 0;
	}

	int isd = (op & 0x20) != 0;
	int fb = isd ? VAXFP_FBITS_D : VAXFP_FBITS_F;

	/* bit-exact softfloat.  ops[].val (+val2 for D) hold the raw VAX bits. */

	switch (op) {
		case 0x56: /* cvtfd: F -> D (exact widening) */
			return vfp_store(&ops[1], vfp_round_to(vfp_op(&ops[0], 0), VAXFP_FBITS_D), 1);

		case 0x76: /* cvtdf: D -> F (rounds) */
			return vfp_store(&ops[1], vfp_round_to(vfp_op(&ops[0], 1), VAXFP_FBITS_F), 0);

		case 0x50:
		case 0x70: { /* movf/movd -- MOV preserves C (vfp_store's setcc clears it) */
			int savec = CC_C, rc = vfp_store(&ops[1], vfp_op(&ops[0], isd), isd);

			CC_C = savec;
			return rc;
		}

		case 0x52:
		case 0x72: /* mnegf/mnegd */
			return vfp_store(&ops[1], vfp_neg(vfp_op(&ops[0], isd)), isd);

		case 0x53:
		case 0x73: /* tstf/tstd */
			vfp_setcc(vfp_op(&ops[0], isd));
			return 1;

		case 0x51:
		case 0x71: { /* cmpf/cmpd */
			int c = vfp_cmp(vfp_op(&ops[0], isd), vfp_op(&ops[1], isd));

			CC_N = (c < 0);
			CC_Z = (c == 0);
			CC_V = 0;
			CC_C = 0;
			return 1;
		}

		/* 2-op: dst OP= src (dst=ops[1],src=ops[0]).  3-op: dst = src2 OP src1
		* (src1=ops[0],src2=ops[1],dst=ops[2]); non-commutative sub/div follow
		* the integer subl3/divl3 convention (ops[1] OP ops[0]).
		*/

		case 0x40:
		case 0x60:
			return vfp_store(&ops[1], vfp_add(vfp_op(&ops[1], isd), vfp_op(&ops[0], isd), fb), isd);

		case 0x41:
		case 0x61:
			return vfp_store(&ops[2], vfp_add(vfp_op(&ops[0], isd), vfp_op(&ops[1], isd), fb), isd);

		case 0x42:
		case 0x62:
			return vfp_store(&ops[1], vfp_sub(vfp_op(&ops[1], isd), vfp_op(&ops[0], isd), fb), isd);

		case 0x43:
		case 0x63:
			return vfp_store(&ops[2], vfp_sub(vfp_op(&ops[1], isd), vfp_op(&ops[0], isd), fb), isd);

		case 0x44:
		case 0x64:
			return vfp_store(&ops[1], vfp_mul(vfp_op(&ops[1], isd), vfp_op(&ops[0], isd), fb), isd);

		case 0x45:
		case 0x65:
			return vfp_store(&ops[2], vfp_mul(vfp_op(&ops[0], isd), vfp_op(&ops[1], isd), fb), isd);

		case 0x46:
		case 0x66:
			return vfp_store(&ops[1], fdiv(vfp_op(&ops[1], isd), vfp_op(&ops[0], isd), fb), isd);

		case 0x47:
		case 0x67:
			return vfp_store(&ops[2], fdiv(vfp_op(&ops[1], isd), vfp_op(&ops[0], isd), fb), isd);
	}

	(void)type;

	return 1;
}

/* Called once from main(): build the operand-signature table (initoptab is
 * static to vaxisa.h, which only this unit includes).
 */

void
core_init(void)
{
	initoptab();

	/* XFC takes no operand specifier.
	 *
	 * as/instrs declares one (ACCI+TYPB), and vaxisa.h leaves it there
	 * because as and das are byte-faithful to the 1981 table and neither is
	 * harmed by it.  A SIMULATOR is: the specifier is decoded before the
	 * instruction body runs, so apsim read whatever byte followed the 0xfc
	 * as an addressing mode.  On real hardware XFC is an opcode the
	 * processor does not implement -- it faults immediately and consumes
	 * nothing after itself.
	 *
	 * Not cosmetic.  A guest reaches this byte by executing data (a jump
	 * through a corrupted pointer, a return into a table), and then the
	 * bytes after it are data too.  Decoding them as an operand can name a
	 * wild address, and the guest gets SIGSEGV at some unrelated location
	 * instead of the SIGILL that says "you are executing data".  Fixed here
	 * rather than in the shared table because, unlike the mnegw/cvtbf/divd3
	 * corrections above it, this one is NOT das-output-neutral: das would
	 * stop printing the phantom operand.  True, but a separate change with
	 * its own baseline to re-verify.
	 */
	Optab[0xfc].nargs = 0;
}
