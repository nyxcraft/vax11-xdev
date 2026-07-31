#include "apsim.h"
#include "apsim_loadparse.h"

/* ---- a.out loader ------------------------------------------------------ */
#define OMAGIC 0407
#define NMAGIC 0410
#define ZMAGIC 0413
#define AOUT_LDPGSZ 4096 /* VAX a.out logical page (NetBSD machine/aout_machdep.h) */

/* Ceiling on the INITIAL data+bss an image may declare.  a_bss / p_memsz are
 * zero-fill and so not bounded by the file, and Brk is what va_valid() tests to
 * decide which pages exist -- so an unchecked huge value would let a tiny image
 * mark almost the whole 4 GB space valid and a runaway guest allocate a host
 * page per guest page (the very DoS the memory-region guard exists to stop).  A
 * real kernel refuses such an exec (RLIMIT_DATA / ENOMEM); 512 MB is far above
 * any real VAX program's initial segment, and the heap still grows past it at
 * run time through brk/sbrk. */
#define VAX_MAXDSIZ 0x20000000u

/* Best-effort era detection: does the text invoke a 4.2-only syscall?  Every
 * V7/3BSD/4.1 syscall number is <=63; 4.2 added the higher numbers and reused
 * 38/40 (which 3BSD left unused) for stat/lstat.  Scans for `chmk $N` (opcode
 * 0xbc + short-literal or word-immediate operand).
 */

static int
text_uses_42_syscall(const unsigned char *b, uint32_t n)
{
	uint32_t i;

	for (i = 0; i + 1 < n; i++) {
		if (b[i] != 0xbc)
			continue; /* chmk */

		int c = b[i + 1], num;

		if (c < 0x40)
			num = c; /* short literal */
		else if (c == 0x8f && i + 3 < n)
			num = b[i + 2] | (b[i + 3] << 8); /* word immediate */
		else
			continue;

		if (num >= 64 || num == 38 || num == 40)
			return 1; /* 4.2-only */
	}

	return 0;
}

/* ---- ELF32-VAX loader (NetBSD/vax) ------------------------------------- *
 * NetBSD/vax userland is statically-linked ELF32 (EM_VAX): the same VAX ISA
 * and the same `chmk`/carry syscall ABI as the a.out lineage -- only the
 * container, the syscall numbers, and the struct layouts differ.  Map each
 * PT_LOAD at its p_vaddr (guest pages are calloc'd, so the bss tail past
 * p_filesz reads back as zero for free) and start at e_entry, which already
 * points at real code -- there is no a.out entry-mask word to skip.
 */

int Knetbsd; /* NetBSD ELF personality (set when an ELF loads) */

/* ELF facts stashed for the NetBSD process-start stack (auxv) */

uint32_t NB_phdr_va, NB_phent, NB_phnum, NB_entry;
uint32_t NB_mmap_next = GMMAP_BASE; /* bump allocator for anonymous mmap */

/* NB_lwp_private is declared _Thread_local near the LWP scheduler (per-LWP TLS). */

/* Read an entire guest image file into a freshly malloc'd buffer.  The image
 * parsers (apsim_loadparse.c) validate the whole file in memory, bounds-checking
 * every attacker-controlled offset, so the loader reads once here and never does
 * fseek/fread at guest-chosen offsets itself.  Returns NULL on any error (the
 * caller die()s); *plen is the byte count on success.  The caller frees.
 */

static unsigned char *
slurp(const char *path, size_t *plen)
{
	FILE *f = fopen(path, "rb");
	long n;
	unsigned char *b;

	if (!f)
		return NULL;

	if (fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) < 0) {
		fclose(f);
		return NULL;
	}

	rewind(f);
	b = malloc((size_t)n ? (size_t)n : 1);

	if (!b) {
		fclose(f);
		return NULL;
	}

	if (fread(b, 1, (size_t)n, f) != (size_t)n) {
		free(b);
		fclose(f);
		return NULL;
	}

	fclose(f);
	*plen = (size_t)n;
	return b;
}

/* Load one ELF image's PT_LOADs at p_vaddr+base (base nonzero only for the
 * ET_DYN interpreter).  Fills *interp with a PT_INTERP path if present.
 * Returns e_entry (+base); *ptop = highest mapped VA (for the brk).  All header
 * validation is parse_elf()'s; here we only apply a validated result.
 */

#define RTLD_BASE 0x70000000u /* where ld.elf_so itself is placed */

uint32_t NB_interp_base;      /* 0 = static; else AT_BASE for rtld */

static uint32_t
load_elf_obj(const char *path, uint32_t base, char *interp,
	     uint32_t *ptop, int is_main)
{
	size_t len;
	unsigned char *b = slurp(path, &len);
	struct elf_image im;
	enum load_err e;
	int s;

	if (!b)
		die("%s: cannot open/read", path);

	e = parse_elf(b, len, base, &im);

	if (e != LOAD_OK) {
		free(b);
		die("%s: %s", path, load_strerror(e));
	}

	for (s = 0; s < im.nseg; s++) {
		if (im.seg[s].filesz) /* bss tail past filesz reads as 0 (calloc'd pages) */
			guest_write(im.seg[s].vaddr, b + im.seg[s].off, im.seg[s].filesz);

		/* the WHOLE memsz range is legitimately touchable, including the
		 * demand-zero bss beyond filesz -- register it so a first touch
		 * there is not mistaken for a wild pointer */
		mem_region_add(im.seg[s].vaddr, im.seg[s].vaddr + im.seg[s].memsz);
	}

	if (interp && im.has_interp)
		memcpy(interp, im.interp, sizeof im.interp);

	if (is_main) {
		NB_entry = im.entry;
		NB_phent = im.phentsize;
		NB_phnum = im.phnum;
		NB_phdr_va = im.phdr_va;
	}

	if (ptop)
		*ptop = im.top;

	free(b);
	return im.entry + base;
}

uint32_t
load_elf(const char *path)
{
	char interp[256];
	uint32_t top = 0, entry, start;

	interp[0] = 0;
	entry = load_elf_obj(path, 0, interp, &top, 1);

	if (top > VAX_MAXDSIZ)
		die("%s: image too large", path);

	Brk = (top + PGMASK) & ~PGMASK;
	NB_interp_base = 0;
	start = entry;

	if (interp[0]) {
		/* Dynamic: the kernel maps the interpreter too and starts THERE;
		 * ld.elf_so relocates itself, loads the DT_NEEDED libraries via
		 * open+mmap, and jumps to the main program's entry (from AT_ENTRY).
		 * The interp path is a guest path -- map it under APSIM_ROOT.
		 */
		NB_interp_base = RTLD_BASE;
		start = load_elf_obj(hostpath_s(interp), RTLD_BASE, 0, 0, 0);

		if (Dbg || Trace)
			fprintf(stderr, "apsim: interp %s at 0x%08x\n", interp, RTLD_BASE);
	}

	if (!Kopenbsd)
		Knetbsd = 1; /* an ELF32-VAX is NetBSD by default; but VAX11_UNIVERSE=
			      * openbsd[elf] has already claimed it for OpenBSD (both are
			      * ELF EM_VAX from the same ISA -- only the syscall ABI and
			      * the process-start protocol differ) */
	KernAuto = 0;

	if (Dbg || Trace)
		fprintf(stderr, "apsim: loaded ELF32-VAX, entry=0x%08x brk=0x%08x\n", start, Brk);

	/* NetBSD/vax setregs starts a process at e_entry + 2: the entry symbol
	 * begins with a 2-byte procedure register-save mask.  Static crt0 pads
	 * the slot with `nop;nop` (why entering at +0 used to work) but
	 * ld.elf_so's _rtld_start has a real `.word 0` there -- 0x00 opcodes,
	 * i.e. halt -- so honoring the convention is mandatory.
	 */
	return start + 2;
}

/* Dispatch on the file's magic: ELF -> load_elf (entry is real code); a.out ->
 * load_aout (+2 to skip the entry mask word).  Returns the ready-to-run PC.
 */

uint32_t
load_image(const char *path)
{
	FILE *f = fopen(path, "rb");
	unsigned char m[4];
	int savechk = MemChk;
	uint32_t entry;

	/* apsim is about to build a fresh address space.  Those writes are its
	 * own, not the guest's, so suspend memory checking for the duration --
	 * otherwise an in-process execve (which runs inside a syscall) would see
	 * the image being laid down as a bad syscall pointer and return EFAULT. */
	MemChk = 0;
	mem_region_reset();

	if (!f)
		die("%s: cannot open", path);

	if (fread(m, 1, 4, f) != 4) {
		fclose(f);
		die("%s: short header", path);
	}

	fclose(f);

	/* publish the guest program name as this host process's comm: it is
	 * where KERN_PROC2 (guest ps) reads p_comm back from, and it survives
	 * in-process guest exec, which the host argv does not reflect
	 */

	const char *b = strrchr(path, '/');

	prctl(PR_SET_NAME, b ? b + 1 : path);

	if (m[0] == 0x7f && m[1] == 'E' && m[2] == 'L' && m[3] == 'F')
		entry = load_elf(path);
	else {
		if (!ForceNetbsd)
			Knetbsd = 0; /* a.out is BSD unless VAX11_UNIVERSE=netbsd forced it */

		entry = load_aout(path) + 2;
	}

	MemChk = savechk;
	return entry;
}

uint32_t
load_aout(const char *path)
{
	size_t len;
	unsigned char *b = slurp(path, &len);
	struct aout_image im;
	enum load_err e;
	uint32_t i, datava;

	if (!b)
		die("%s: cannot open", path);

	e = parse_aout(b, len, &im);

	if (e != LOAD_OK) {
		free(b);
		die("%s: %s", path, load_strerror(e));
	}

	if (KernAuto) { /* re-detect the era for each loaded image (text bytes only) */
		Kern = text_uses_42_syscall(b + im.toff, im.text) ? 42 : 41;

		if (!DirfmtExplicit)
			Dir42 = (Kern >= 42);

		if (Dbg || Trace)
			fprintf(stderr, "apsim: kernel auto-detected %s (%s dirs)\n",
				Kern >= 42 ? "4.2+" : "<=4.1", Dir42 ? "FFS" : "16-byte");
	}

	/* text at VA 0; data follows.  OMAGIC packs data right after text; NMAGIC/
	 * ZMAGIC round the data VA up to the era's logical page, and the loader
	 * must round exactly as the linker did or the .comm symbols ld places just
	 * past bss fault on first touch (e.g. cerror's `movl r0,_errno').
	 *
	 * vax11-ld now emits each era's NATIVE page: 512 for 32V/System III/V.2,
	 * 1024 for 3BSD and 4.x -- the same 1024 the real 3BSD/4.x ld used.  So:
	 *   - ZMAGIC is 4.x by construction, so it is 1024 whatever set the era,
	 *     including the auto path (the magic itself dates it);
	 *   - an NMAGIC data page needs the era to tell 32V (512) from 3BSD (1024),
	 *     so 1024 applies when 3BSD/4.x was chosen explicitly, and the auto
	 *     path (which cannot tell them apart) keeps the 512-byte VAX page.
	 * OMAGIC, still the commonest, rounds nothing. */
	/* NetBSD/OpenBSD MID-tagged images load at 0x1000 (the 32-byte header
	 * maps as the head of the text segment, page 0 left unmapped); every
	 * other era loads text at VA 0. */
	uint32_t base = im.txtaddr;

	for (i = 0; i < im.text; i++)
		wb(base + i, b[im.toff + i]);

	{
		uint32_t pgrnd = im.midtag ? (AOUT_LDPGSZ - 1u)
			       : (im.magic == ZMAGIC
				  || (!KernAuto && (Kern == 30 || Kern >= 41)))
				 ? 1023u : 511u;
		datava = (im.magic == OMAGIC) ? base + im.text
					      : ((base + im.text + pgrnd) & ~pgrnd);
	}

	for (i = 0; i < im.data; i++)
		wb(datava + i, b[im.toff + im.text + i]);

	{
		uint64_t brk = (uint64_t)datava + im.data + im.bss;

		if (brk > VAX_MAXDSIZ) {
			free(b);
			die("%s: data+bss segment too large", path);
		}

		Brk = (uint32_t)brk;
	}
	free(b);
	return im.entry;
}

/* ---- stack / argv-envp setup (mirrors kernel exec) --------------------- */

#define USRSTACK (0x80000000u - 8u * 512u) /* 0x7ffff000 */
#define STACKMAX (8u * 1024 * 1024)	   /* how far below USRSTACK the guest
					    * may grow the stack on demand,
					    * matching a typical RLIMIT_STACK */

uint32_t
setup_stack(int argc, char **argv, char **envp)
{
	mem_region_add(USRSTACK - STACKMAX, 0x80000000u); /* demand-grown stack */

	uint32_t sp, ucp, ap;
	int nc = 0, na = 0, ne = 0, i;
	int envc = 0;

	for (i = 0; i < argc; i++)
		nc += strlen(argv[i]) + 1, na++;

	for (i = 0; envp && envp[i]; i++)
		nc += strlen(envp[i]) + 1, na++, ne++, envc++;

	/* string area just below USRSTACK */
	ucp = USRSTACK - nc - 4;

	/* pointer array: argc word + na ptrs + null + null */
	ap = ucp - (na * 4) - 3 * 4;
	sp = ap;
	w32(ap, na - ne);
	ap += 4; /* argc */
	uint32_t strp = ucp;

	for (i = 0; i < argc; i++) {
		w32(ap, strp);
		ap += 4;
		guest_write(strp, argv[i], strlen(argv[i]) + 1);
		strp += strlen(argv[i]) + 1;
	}

	w32(ap, 0);
	ap += 4; /* argv null */

	for (i = 0; envp && envp[i]; i++) {
		w32(ap, strp);
		ap += 4;
		guest_write(strp, envp[i], strlen(envp[i]) + 1);
		strp += strlen(envp[i]) + 1;
	}

	w32(ap, 0);
	ap += 4; /* envp null */
	return sp;
}

/* ---- NetBSD/vax process start ----------------------------------------- *
 * NetBSD's crt0 __start enters with r9 = &ps_strings, r7 = cleanup(0).  Its
 * ___start reads argc/argv/environ out of the ps_strings struct, then finds
 * the ELF auxv at ps_argvstr[argc+envc+2] -- i.e. a contiguous SVR4 stack:
 *   argc, argv[], NULL, envp[], NULL, {AT_type,AT_val}..., AT_NULL
 * We lay that down, put a struct ps_strings at PS_STRINGS (USRSTACK-16)
 * pointing into it, and return SP (= &argc); the caller sets r9/r7.
 */

#define NB_AT_NULL 0
#define NB_AT_PHDR 3
#define NB_AT_PHENT 4
#define NB_AT_PHNUM 5
#define NB_AT_PAGESZ 6
#define NB_AT_BASE 7
#define NB_AT_FLAGS 8
#define NB_AT_ENTRY 9
#define NB_AT_STACKBASE 13
#define NB_AT_EUID 2000
#define NB_AT_RUID 2001
#define NB_AT_EGID 2002
#define NB_AT_RGID 2003
uint32_t NB_ps_strings; /* r9 for the started image */

uint32_t
setup_stack_nb(int argc, char **argv, char **envp)
{
	mem_region_add(USRSTACK - STACKMAX, 0x80000000u); /* demand-grown stack */

	uint32_t aux[32];

	unsigned na = 0;
	uint32_t nc = 0, ps, strbase, arr, p, strp, argv_arr, env_arr, words;
	int envc = 0, i;

	for (i = 0; i < argc; i++)
		nc += strlen(argv[i]) + 1;

	for (i = 0; envp && envp[i]; i++) {
		nc += strlen(envp[i]) + 1;
		envc++;
	}

	aux[na++] = NB_AT_PHDR;
	aux[na++] = NB_phdr_va;
	aux[na++] = NB_AT_PHENT;
	aux[na++] = NB_phent;
	aux[na++] = NB_AT_PHNUM;
	aux[na++] = NB_phnum;
	aux[na++] = NB_AT_PAGESZ;
	aux[na++] = PGSZ;
	aux[na++] = NB_AT_BASE;
	aux[na++] = NB_interp_base; /* 0 = static */
	aux[na++] = NB_AT_FLAGS;
	aux[na++] = 0;
	aux[na++] = NB_AT_ENTRY;
	aux[na++] = NB_entry;
	aux[na++] = NB_AT_STACKBASE;
	aux[na++] = USRSTACK;
	aux[na++] = NB_AT_EUID;
	aux[na++] = Guid;
	aux[na++] = NB_AT_RUID;
	aux[na++] = Guid;
	aux[na++] = NB_AT_EGID;
	aux[na++] = Ggid;
	aux[na++] = NB_AT_RGID;
	aux[na++] = Ggid;
	aux[na++] = NB_AT_NULL;
	aux[na++] = 0;
	ps = USRSTACK - 16;		      /* struct ps_strings */
	strbase = (ps - nc) & ~3u;	      /* string area just below it */
	words = 1 + argc + 1 + envc + 1 + na; /* argc, argv, 0, envp, 0, aux pairs */
	arr = (strbase - words * 4) & ~7u;
	p = arr;
	strp = strbase;
	w32(p, argc);
	p += 4;
	argv_arr = p;

	for (i = 0; i < argc; i++) {
		w32(p, strp);
		p += 4;
		guest_write(strp, argv[i], strlen(argv[i]) + 1);
		strp += strlen(argv[i]) + 1;
	}

	w32(p, 0);
	p += 4;
	env_arr = p;

	for (i = 0; envp && envp[i]; i++) {
		w32(p, strp);
		p += 4;
		guest_write(strp, envp[i], strlen(envp[i]) + 1);
		strp += strlen(envp[i]) + 1;
	}

	w32(p, 0);
	p += 4;

	for (i = 0; i < (int)na; i++) {
		w32(p, aux[i]);
		p += 4;
	}

	w32(ps + 0, argv_arr);
	w32(ps + 4, argc);
	w32(ps + 8, env_arr);
	w32(ps + 12, envc);
	NB_ps_strings = ps;
	return arr;
}
