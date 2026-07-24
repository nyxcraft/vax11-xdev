#include "apsim.h"

/* ---- a.out loader ------------------------------------------------------ */
#define OMAGIC 0407
#define NMAGIC 0410
#define ZMAGIC 0413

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
uint32_t NB_mmap_next = 0x40000000; /* bump allocator for anonymous mmap */

/* NB_lwp_private is declared _Thread_local near the LWP scheduler (per-LWP TLS). */

static uint32_t
rd32le(const unsigned char *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint32_t
rd16le(const unsigned char *p)
{
	return p[0] | p[1] << 8;
}

/* Load one ELF image's PT_LOADs at p_vaddr+base (base nonzero only for the
 * ET_DYN interpreter).  Fills *interp with a PT_INTERP path if present.
 * Returns e_entry (+base); *ptop = highest mapped VA (for the brk).
 */

#define RTLD_BASE 0x70000000u /* where ld.elf_so itself is placed */

uint32_t NB_interp_base;      /* 0 = static; else AT_BASE for rtld */

static uint32_t
load_elf_obj(const char *path, uint32_t base, char *interp,
	     uint32_t *ptop, int is_main)
{
	FILE *f = fopen(path, "rb");
	unsigned char eh[52], ph[32];
	uint32_t entry, phoff, phnum, phentsize, i, top = 0;
	long flen;

	if (!f)
		die("%s: cannot open", path);

	fseek(f, 0, SEEK_END);
	flen = ftell(f);
	fseek(f, 0, SEEK_SET);

	if (fread(eh, 1, 52, f) != 52)
		die("%s: short ELF header", path);

	if (eh[4] != 1 || eh[5] != 1)
		die("%s: not ELF32 little-endian", path);

	if (rd16le(eh + 18) != 75)
		die("%s: not EM_VAX (e_machine=%u)", path, rd16le(eh + 18));

	entry = rd32le(eh + 24);
	phoff = rd32le(eh + 28);
	phentsize = rd16le(eh + 42);
	phnum = rd16le(eh + 44);

	/* Structural validation before trusting the phdr table: the loop reads
	 * exactly-32-byte program headers, so e_phentsize must be 32, and the
	 * whole table must lie within the file.  Checking phoff + phnum*phentsize
	 * against flen in 64-bit up front also guarantees the per-iteration
	 * (phoff + i*phentsize) fseek offset cannot wrap uint32_t below.
	 */
	if (flen < 0)
		die("%s: cannot determine file size", path);

	if (phnum && phentsize != 32)
		die("%s: e_phentsize %u (want 32 for ELF32-VAX)", path, phentsize);

	if ((uint64_t)phoff + (uint64_t)phnum * phentsize > (uint64_t)flen)
		die("%s: phdr table (off 0x%x, %u x %u) exceeds the %ld-byte file", path, phoff, phnum, phentsize, flen);

	if (is_main) {
		NB_entry = entry;
		NB_phent = phentsize;
		NB_phnum = phnum;
		NB_phdr_va = 0;
	}

	for (i = 0; i < phnum; i++) {
		uint32_t ptype, poff, pvaddr, pfilesz, pmemsz;

		fseek(f, phoff + i * phentsize, SEEK_SET);

		if (fread(ph, 1, 32, f) != 32)
			die("%s: short program header", path);

		ptype = rd32le(ph + 0);
		poff = rd32le(ph + 4);
		pvaddr = rd32le(ph + 8) + base;
		pfilesz = rd32le(ph + 16);
		pmemsz = rd32le(ph + 20);

		if (ptype == 3 && interp) { /* PT_INTERP */
			uint32_t n = pfilesz;

			if (n > 255)
				n = 255;

			fseek(f, poff, SEEK_SET);

			if (fread(interp, 1, n, f) != n)
				die("%s: short PT_INTERP", path);

			interp[n] = 0;
			continue;
		}

		if (ptype != 1)
			continue; /* PT_LOAD only */

		if (pfilesz > pmemsz) /* file image can't exceed the memory image */
			die("%s: PT_LOAD filesz 0x%x exceeds memsz 0x%x", path, pfilesz, pmemsz);

		if (pfilesz) {
			unsigned char *seg;

			if (flen < 0 || (uint64_t)poff + pfilesz > (uint64_t)flen) /* must fit the file */
				die("%s: PT_LOAD off/filesz (0x%x/0x%x) exceed the %ld-byte file", path, poff, pfilesz, flen);

			seg = malloc(pfilesz);

			if (!seg)
				die("%s: out of memory loading segment", path);

			fseek(f, poff, SEEK_SET);

			if (fread(seg, 1, pfilesz, f) != pfilesz) {
				free(seg);
				die("%s: short PT_LOAD read", path);
			}

			guest_write(pvaddr, seg, pfilesz);
			free(seg);
		}

		if (is_main && poff <= phoff && phoff < poff + pfilesz) /* segment holding the phdrs */
			NB_phdr_va = pvaddr + (phoff - poff);

		if (pvaddr + pmemsz > top)
			top = pvaddr + pmemsz; /* bss reads as 0 (calloc'd pages) */
	}

	fclose(f);

	if (ptop)
		*ptop = top;

	return entry + base;
}

uint32_t
load_elf(const char *path)
{
	char interp[256];
	uint32_t top = 0, entry, start;

	interp[0] = 0;
	entry = load_elf_obj(path, 0, interp, &top, 1);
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

	Knetbsd = 1;
	KernAuto = 0; /* ELF VAX == NetBSD personality */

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
		return load_elf(path);

	if (!ForceNetbsd)
		Knetbsd = 0; /* a.out is BSD unless APSIM_KERNEL=netbsd forced it */

	return load_aout(path) + 2;
}

uint32_t
load_aout(const char *path)
{
	FILE *f = fopen(path, "rb");
	uint32_t magic, text, data, bss, syms, entry, trsize, drsize;
	unsigned char hdr[32];
	uint32_t toff, va, i;
	unsigned char *buf;
	long flen;

	if (!f)
		die("%s: cannot open", path);

	if (fread(hdr, 1, 32, f) != 32)
		die("%s: short header", path);

	magic = hdr[0] | hdr[1] << 8 | hdr[2] << 16 | (uint32_t)hdr[3] << 24;
	text = hdr[4] | hdr[5] << 8 | hdr[6] << 16 | (uint32_t)hdr[7] << 24;
	data = hdr[8] | hdr[9] << 8 | hdr[10] << 16 | (uint32_t)hdr[11] << 24;
	bss = hdr[12] | hdr[13] << 8 | hdr[14] << 16 | (uint32_t)hdr[15] << 24;
	syms = hdr[16] | hdr[17] << 8 | hdr[18] << 16 | (uint32_t)hdr[19] << 24;
	entry = hdr[20] | hdr[21] << 8 | hdr[22] << 16 | (uint32_t)hdr[23] << 24;
	trsize = hdr[24] | hdr[25] << 8 | hdr[26] << 16 | (uint32_t)hdr[27] << 24;
	drsize = hdr[28] | hdr[29] << 8 | hdr[30] << 16 | (uint32_t)hdr[31] << 24;
	(void)syms;
	(void)trsize;
	(void)drsize;

	if (magic != OMAGIC && magic != NMAGIC && magic != ZMAGIC)
		die("%s: not a VAX a.out (magic 0%o)", path, magic);

	toff = (magic == ZMAGIC) ? 1024 : 32;
	fseek(f, 0, SEEK_END);
	flen = ftell(f);
	fseek(f, toff, SEEK_SET);
	uint64_t need = (uint64_t)text + data; /* checked: no 32-bit wrap, must fit the file */

	if (flen < 0 || (uint64_t)toff + need > (uint64_t)flen)
		die("%s: header text/data (0x%x/0x%x) exceed the %ld-byte file", path, text, data, flen);

	buf = malloc(need ? need : 1);

	if (!buf)
		die("%s: out of memory loading image", path);

	if (fread(buf, 1, need, f) != need)
		die("%s: short read", path);

	fclose(f);

	if (KernAuto) { /* re-detect the era for each loaded image */
		Kern = text_uses_42_syscall(buf, text) ? 42 : 41;

		if (!DirfmtExplicit)
			Dir42 = (Kern >= 42);

		if (Dbg || Trace)
			fprintf(stderr, "apsim: kernel auto-detected %s (%s dirs)\n",
				Kern >= 42 ? "4.2+" : "<=4.1", Dir42 ? "FFS" : "16-byte");
	}

	/* text at VA 0; data follows (NMAGIC/ZMAGIC page-align data start) */
	va = 0;

	for (i = 0; i < text; i++)
		wb(va + i, buf[i]);

	uint32_t datava = (magic == OMAGIC) ? text : ((text + PGSZ - 1) & ~(PGSZ - 1));

	/* 4.1 rounds to NBPG=512, not host PGSZ; data VA = round(text,512) */
	datava = (magic == OMAGIC) ? text : ((text + 511) & ~511u);

	for (i = 0; i < data; i++)
		wb(datava + i, buf[text + i]);

	Brk = datava + data + bss;
	free(buf);
	(void)flen;
	return entry;
}

/* ---- stack / argv-envp setup (mirrors kernel exec) --------------------- */

#define USRSTACK (0x80000000u - 8u * 512u) /* 0x7ffff000 */

uint32_t
setup_stack(int argc, char **argv, char **envp)
{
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
