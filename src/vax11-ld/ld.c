/*
 * vax11-ld -- link VAX objects and archives into an executable or a library.
 *
 * usage: vax11-ld [-o out] [-e sym] [-N|-z] [-r] [-s] [-L dir] [-l name]
 *                 [-shared] [-soname name] [-dynamic-linker path] [-R name]
 *                 file ...
 *
 *   -o out            output (default a.out)
 *   -e sym            entry symbol (default the first text address)
 *   -N / -z           a.out OMAGIC 0407 (default) / ZMAGIC 0413
 *   -r                keep relocation, stay relinkable
 *   -s                strip the output
 *   -L dir            a directory to search
 *   -l name           link libNAME.so from it, or libNAME.a -- shared first
 *   -R name           record a DT_NEEDED without opening anything
 *   -shared           emit ET_DYN linked at zero, not an executable
 *   -soname name      what the library calls itself, for DT_SONAME
 *   -dynamic-linker p PT_INTERP: who loads this at run time
 *
 * Two input formats, two output shapes.  a.out in and a.out out is the
 * original job and still the default; ELF in and ELF out is the path that
 * carries dynamic linking, and the two do not mix in one link.
 *
 * The three jobs, and what each one costs:
 *
 *   resolve   Every undefined symbol must find a definition.  Archives are
 *             searched REPEATEDLY until a pass adds nothing, because a member
 *             pulled in to satisfy one symbol arrives with undefined symbols
 *             of its own -- a single pass links libraries that happen to be
 *             in dependency order and silently fails on the ones that are not.
 *             With -l, a shared library is opened and read, so a symbol
 *             nothing defines is an error here rather than a load failure on
 *             another machine.
 *
 *   lay out   Text from every object, then data, then bss.  Each object's
 *             segments move by a different amount, and the amount is what
 *             relocation is applied with.  For ELF the text and data become
 *             separate page-aligned PT_LOADs: a loader maps segments, so
 *             p_offset and p_vaddr must agree modulo p_align, and one page
 *             cannot hold both r-x and rw- content.  ld.elf_so refuses a
 *             single-segment shared object outright -- it opens the file and
 *             then reports it as `not found'.
 *
 *   relocate  For each record: add the resolved symbol value if it is
 *             external, or the distance that segment moved if it is not, then
 *             subtract the final address if it is pc-relative.  a.out is REL,
 *             so the addend is already IN the bytes and the patch reads and
 *             adds; ELF is RELA and the addend is in the record, so it
 *             writes.
 *
 * Dynamic linking, when there is a library to link against:
 *
 *   A call to an imported symbol is not patched with a value, it has its
 *   ADDRESSING MODE changed -- L^(pc) becomes L^(pc) deferred, so the
 *   displacement names a GOT slot rather than the callee.  Taking an address
 *   is the same trick one level up: pushal becomes pushl of the same slot.
 *   Both are R_VAX_PC32 in the input, so the opcode has to be read to tell
 *   them apart.
 *
 *   Four dynamic relocation types come out of that.  JMP_SLOT for a call,
 *   through a PLT stub that is a real VAX procedure with an entry mask,
 *   because the call site CALLS it.  GLOB_DAT for an address taken.  COPY for
 *   a data object a library defines, whose space is reserved here and filled
 *   by the loader, since an executable's data references are fixed addresses
 *   with no indirection left to redirect.  RELATIVE for a pointer in a
 *   library's own data.  The PLT format was read out of NetBSD 10/vax
 *   /bin/echo rather than from a specification.
 *
 * Nothing in the output is both writable and executable.  The PLT is the only
 * part of the dynamic trailer that is ever jumped to, so it is reserved after
 * the text and the rest stays with the data.
 */
#include <sys/stat.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PATH_MAX_ISH 4400

#include "vaxar.h"
#include "vaxobj.h"
#include "universe.h"

static const char *Prog = "vax11-ld";
static const char *Outname = "a.out";
static const char *Entrysym;
static int Sflag, Rflag, Errors;

/* -R name: record a DT_NEEDED.  Slice two of dynamic support -- the structures
 * ld.elf_so reads are emitted and verifiable, while every symbol is still
 * resolved statically, so the program must behave EXACTLY as before.  That is
 * the point: prove the headers before anything depends on them.
 *
 * PT_INTERP is deliberately not emitted yet.  It is what hands the file to
 * ld.elf_so, and there is nothing for the loader to resolve until .dynsym, the
 * GOT and the PLT exist.  Emitting it now would produce a file that loads and
 * fails inside the loader -- the exact failure mode this decomposition avoids. */
static char *Needed[32];
static int   Nneeded;
static const char *Interp;	/* -dynamic-linker: the PT_INTERP string */
/* Sites in a shared library's DATA holding a link-time address.  The library
 * is linked at zero, so each is short by the load base until the loader adds
 * it; one R_VAX_RELATIVE per site says so.  Collected in the pre-pass because
 * .rela.dyn has to be sized before the trailer is laid out, and filled during
 * relocation when the value is finally known.
 *
 * The addend carries the address and the field is written with it too, which
 * is what libc.so.12 does -- every one of its RELATIVE records has r_addend
 * equal to the longword it points at. */
/* Where the PLT goes: reserved after the text sections so it lands in the
 * executable segment.  The rest of the trailer -- .dynstr, .dynsym, .hash,
 * the relocation tables, the GOT and .dynamic -- is data as far as the
 * hardware is concerned, and only the stubs are ever jumped to.  Splitting
 * just this one section is what lets the data segment stop being executable
 * without teaching build_dyn to lay itself out in two phases.
 *
 * The reservation is sized from the undefined-symbol count taken BEFORE
 * relocation, which can overshoot: a symbol later satisfied by an R_VAX_COPY
 * stops being an import and gives its stub back.  Over-reserving costs twelve
 * unused bytes each and nothing else; under-reserving would put the stubs on
 * top of the data. */
static uint32_t Pltva;
static long	Pltres;
static uint32_t Relsite[8192];
static long	Nrelsite;
static const char *Soname;	/* -soname: what the library calls itself */
static int	   Shared;	/* -shared: emit ET_DYN, not an executable */
static uint32_t Omagic = 0407;
static int	Magic_explicit;	/* -N/-n/-z given: keep it, do not derive from era */
static int	Sys3syms;	/* emit 8-char inline-name symbols (pre-flexnames era) */
static int	Midtag;		/* NetBSD/OpenBSD a.out era: MID_VAX-tagged, text at 0x1000 */

/* The VAX page is 512 bytes, and that is what decides the data address for
 * NMAGIC and ZMAGIC -- not the host's page size, which is a different number on
 * every machine this cross-toolchain runs on.  Getting it from the host would
 * produce a file that loads on the builder and nowhere else.  3BSD and 4.x
 * round the data segment to 1024 instead; that page comes from the era below. */
#define VAX_NBPG 512

/* The ELF segment alignment.  Not VAX_NBPG: that is the a.out page, which
 * decides where NMAGIC data starts.  This is the granularity at which a loader
 * maps, and it is what forces the text and data apart. */
#define ELF_PAGE 0x1000

static void
die(const char *fmt, ...)
{
	va_list ap;

	fprintf(stderr, "%s: ", Prog);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	exit(1);
}

static void
ple32(unsigned char *p, uint32_t v)
{
	p[0] = (unsigned char)v;
	p[1] = (unsigned char)(v >> 8);
	p[2] = (unsigned char)(v >> 16);
	p[3] = (unsigned char)(v >> 24);
}

/* ------------------------------------------------------------- input files */

struct obj {
	char	       name[256];
	unsigned char *d;
	long	       n;
	struct vo_exec e;
	uint32_t       tbase, dbase, bbase; /* where its segments ended up */
	int	       used;
	long	       symbase; /* index of its first symbol in the global table */
};

static struct obj Obj[512];
static int	  Nobj;

struct gsym {
	char	 name[256];
	uint32_t value;
	int	 defined;
	int	 seg;	  /* VO_N_TEXT/DATA/BSS of the definition; kept for -r output */
	int	 common;  /* N_UNDF with a value: size wanted, not an address */
	int	 dataref; /* an import whose ADDRESS is taken, not just called */
	int	 copyrel; /* a library's data object, copied into this image */
	uint32_t size;
};

static struct gsym Gsym[8192];
#define GSYM_CAP ((int)(sizeof Gsym / sizeof *Gsym))	/* Ngsym is kept below this */
static int	   Ngsym;

static int
find_gsym(const char *name)
{
	int i;

	for (i = 0; i < Ngsym; i++)
		if (!strcmp(Gsym[i].name, name))
			return i;

	return -1;
}

static int
add_gsym(const char *name)
{
	int i = find_gsym(name);

	if (i >= 0)
		return i;

	if (Ngsym >= (int)(sizeof Gsym / sizeof *Gsym))
		die("too many symbols");

	snprintf(Gsym[Ngsym].name, sizeof Gsym[Ngsym].name, "%s", name);
	return Ngsym++;
}

/* Record what one object defines and what it wants.  A common block -- N_UNDF
 * with a non-zero value -- is neither: it is a request for storage, granted
 * only if nothing else defines the name, and sized by the largest request. */
static void
scan_syms(struct obj *o)
{
	long i, ns = vo_nsyms(&o->e);

	for (i = 0; i < ns; i++) {
		struct vo_sym s;
		int g;

		if (!vo_sym_at(o->d, o->n, &o->e, i, &s) || !s.name[0])
			continue;

		/* ELF says binding and section separately; a.out packs both
		 * into n_type.  Reading one with the other's rules finds no
		 * globals at all, which looks exactly like a link where
		 * nothing was defined. */
		if (o->e.fmt == VO_ELF32) {
			int bind = (s.type >> 4) & 0xf;
			int shndx = s.desc;

			if (bind == 0)
				continue; /* local */

			g = add_gsym(s.name);

			if (shndx == VO_SHN_UNDEF) {
				if (s.value && s.value > Gsym[g].size) {
					Gsym[g].common = 1;
					Gsym[g].size = s.value;
				}

				continue;
			}

			if (shndx == (int)VO_SHN_COMMON) {
				/* An ELF common carries its SIZE in st_size
				 * and its alignment in st_value.  This case
				 * was missing, so a common fell through to
				 * the defined path below -- "defined" at
				 * st_value, which is the alignment, 4.  Every
				 * common in the link therefore landed at
				 * bss+4, all overlapping, and a store to any
				 * of them scribbled on all of them.  A test
				 * that wrote one variable and read it back
				 * passed; a test that wrote a SECOND variable
				 * in between did not.  A definition
				 * elsewhere beats a common, per the usual
				 * rules. */
				if (!Gsym[g].defined
				    && s.size > Gsym[g].size) {
					Gsym[g].common = 1;
					Gsym[g].size = s.size;
				}

				continue;
			}

			if (Gsym[g].defined) {
				fprintf(stderr, "%s: %s: multiply defined\n",
					Prog, s.name);
				Errors++;
				continue;
			}

			Gsym[g].defined = 1;
			Gsym[g].common = 0; /* a definition beats a common */
			continue;
		}

		if (!(s.type & VO_N_EXT) || (s.type & VO_N_STAB))
			continue;

		g = add_gsym(s.name);

		if ((s.type & VO_N_TYPE) == VO_N_UNDF) {
			if (s.value && s.value > Gsym[g].size) {
				Gsym[g].common = 1;
				Gsym[g].size = s.value;
			}

			continue;
		}

		if (Gsym[g].defined) {
			fprintf(stderr, "%s: %s: multiply defined\n", Prog,
				s.name);
			Errors++;
			continue;
		}

		Gsym[g].defined = 1;
		Gsym[g].common = 0;
	}
}

static void
load_object(const unsigned char *d, long n, const char *name)
{
	struct obj *o;

	if (Nobj >= (int)(sizeof Obj / sizeof *Obj))
		die("too many objects");

	o = &Obj[Nobj];
	memset(o, 0, sizeof *o);
	snprintf(o->name, sizeof o->name, "%s", name);
	o->d = malloc((size_t)(n ? n : 1));

	if (!o->d)
		die("out of memory");

	memcpy(o->d, d, (size_t)n);
	o->n = n;

	if (!vo_detect(o->d, n, &o->e)) {
		fprintf(stderr, "%s: %s: not a VAX object\n", Prog, name);
		Errors++;
		free(o->d);
		return;
	}

	o->used = 1;
	Nobj++;
	scan_syms(o);
}

/* Is this member already in?  Members are named "archive(member)". */
static int
have_member(const char *full)
{
	int j;

	for (j = 0; j < Nobj; j++)
		if (!strcmp(Obj[j].name, full))
			return 1;

	return 0;
}

/* The ranlib index, if the archive has one.  __.SYMDEF is a longword count of
 * BYTES of entries, then {string offset, member header offset} pairs, then a
 * longword string size and the strings -- all in VAX order.  Using it is the
 * whole reason ranlib exists: without it every member's symbol table has to be
 * read on every sweep.
 *
 * A stale index is the hazard.  It records OFFSETS, so an archive edited after
 * ranlib ran points at whatever now sits there.  Every offset is therefore
 * checked to land on a real member header before it is believed, and the index
 * is abandoned wholesale if one does not -- falling back to scanning, which is
 * always correct if slower.  Trusting half a stale index would pull in
 * arbitrary members. */
static int
symdef_sweep(const unsigned char *d, long n, const char *name, long symdef,
	     long symsize)
{
	const unsigned char *b = d + symdef;
	long tab, strsz, i;
	int added = 0;

	if (symsize < 8)
		return -1;

	tab = (long)vo_le32(b);

	if (tab < 0 || tab % 8 || tab + 8 > symsize)
		return -1;

	strsz = (long)vo_le32(b + 4 + tab);

	if (strsz < 0 || 4 + tab + 4 + strsz > symsize)
		return -1;

	for (i = 0; i < tab / 8; i++) {
		uint32_t strx = vo_le32(b + 4 + i * 8);
		long off = (long)vo_le32(b + 4 + i * 8 + 4);
		char nm[256], full[4400], sz[11];
		long k = 0, msize;
		int g;

		if ((long)strx >= strsz || off <= 0 || off + AR_HDRSZ > n)
			return -1;

		/* the offset must land on a header, or the index is stale */
		if (memcmp(d + off + ARH_FMAG, AR_FMAG, 2))
			return -1;

		while (strx + k < (uint32_t)strsz
		       && b[4 + tab + 4 + strx + k] && k < (long)sizeof nm - 1)
			nm[k] = (char)b[4 + tab + 4 + strx + k], k++;

		nm[k] = 0;
		g = find_gsym(nm);

		if (g < 0 || Gsym[g].defined)
			continue;

		{
			char mem[64];
			int c;

			memcpy(mem, d + off + ARH_NAME, AR_NAMELEN);
			mem[AR_NAMELEN] = 0;

			for (c = AR_NAMELEN - 1; c >= 0 && mem[c] == ' '; c--)
				mem[c] = 0;

			c = (int)strlen(mem);

			if (c > 1 && mem[c - 1] == '/')
				mem[c - 1] = 0;

			memcpy(sz, d + off + ARH_SIZE, 10);
			sz[10] = 0;
			msize = strtol(sz, NULL, 10);

			if (msize < 0 || off + AR_HDRSZ + msize > n)
				return -1;

			snprintf(full, sizeof full, "%s(%s)", name, mem);

			if (have_member(full))
				continue;

			load_object(d + off + AR_HDRSZ, msize, full);
			added = 1;
		}
	}

	return added;
}

/* An archive contributes only the members that are needed, and neediness
 * spreads: a member pulled in brings its own undefined symbols, which may name
 * a member earlier in the same archive.  So the archive is swept again until a
 * sweep adds nothing. */
static void
load_archive(const unsigned char *d, long n, const char *name)
{
	long symdef = 0, symsize = 0;

	/* Find the index once, before any sweeping. */
	if (!memcmp(d, AR_MAGIC, AR_SMAGIC) && AR_SMAGIC + AR_HDRSZ <= n
	    && !memcmp(d + AR_SMAGIC + ARH_FMAG, AR_FMAG, 2)) {
		char nm[32], sz[11];
		int k;

		memcpy(nm, d + AR_SMAGIC + ARH_NAME, AR_NAMELEN);
		nm[AR_NAMELEN] = 0;

		for (k = AR_NAMELEN - 1; k >= 0 && nm[k] == ' '; k--)
			nm[k] = 0;

		if (!strcmp(nm, AR_BSD_SYM)) {
			memcpy(sz, d + AR_SMAGIC + ARH_SIZE, 10);
			sz[10] = 0;
			symsize = strtol(sz, NULL, 10);
			symdef = AR_SMAGIC + AR_HDRSZ;

			if (symsize < 0 || symdef + symsize > n)
				symdef = 0;
		}
	}

	if (symdef) {
		int r, any = 1;

		while (any) {
			r = symdef_sweep(d, n, name, symdef, symsize);

			if (r < 0) {
				fprintf(stderr, "%s: %s: symbol index is stale "
					"or malformed; scanning members\n",
					Prog, name);
				symdef = 0;
				break;
			}

			any = r;
		}

		if (symdef)
			return;
	}

	{
		int added = 1;

		while (added) {
		long p = AR_SMAGIC;

		added = 0;

		if (memcmp(d, AR_MAGIC, AR_SMAGIC))
			return;

		while (p + AR_HDRSZ <= n
		       && !memcmp(d + p + ARH_FMAG, AR_FMAG, 2)) {
			char nm[64], sz[11], full[400];
			long size;
			int k, want = 0;
			struct vo_exec me;
			long i, ns;

			memcpy(nm, d + p + ARH_NAME, AR_NAMELEN);
			nm[AR_NAMELEN] = 0;

			for (k = AR_NAMELEN - 1; k >= 0 && nm[k] == ' '; k--)
				nm[k] = 0;

			k = (int)strlen(nm);

			if (k > 1 && nm[k - 1] == '/')
				nm[k - 1] = 0;

			memcpy(sz, d + p + ARH_SIZE, 10);
			sz[10] = 0;
			size = strtol(sz, NULL, 10);

			if (size < 0 || p + AR_HDRSZ + size > n)
				break;

			snprintf(full, sizeof full, "%s(%s)", name, nm);

			if (strcmp(nm, AR_BSD_SYM) && strcmp(nm, "/")
			    && strcmp(nm, "//")
			    && vo_detect(d + p + AR_HDRSZ, size, &me)
			    && me.fmt != VO_ELF32) {
				int already = 0;
				int j;

				for (j = 0; j < Nobj; j++)
					if (!strcmp(Obj[j].name, full))
						already = 1;

				/* Does it define something still wanted? */
				ns = vo_nsyms(&me);

				for (i = 0; !already && i < ns; i++) {
					struct vo_sym s;
					int g;

					if (!vo_sym_at(d + p + AR_HDRSZ, size,
						       &me, i, &s)
					    || !s.name[0])
						continue;

					if (!(s.type & VO_N_EXT)
					    || (s.type & VO_N_STAB)
					    || (s.type & VO_N_TYPE) == VO_N_UNDF)
						continue;

					g = find_gsym(s.name);

					if (g >= 0 && !Gsym[g].defined) {
						want = 1;
						break;
					}
				}

				if (want) {
					load_object(d + p + AR_HDRSZ, size, full);
					added = 1;
				}
			}

			p += AR_HDRSZ + AR_PAD(size);
		}
	}
	}
}

/* ---- shared libraries, read rather than merely named ---------------------
 *
 * -R takes a bare string and writes it into DT_NEEDED; -l opens the library.
 * That difference is the whole point: once the file is open the linker knows
 * which symbols it actually defines, so an import that nothing provides can
 * be reported here instead of becoming a load failure on some other machine.
 *
 * A shared object need not have section headers -- strip removes them and the
 * loader never wanted them -- so .dynsym is reached the way ld.elf_so reaches
 * it: PT_DYNAMIC, then DT_SYMTAB and DT_STRTAB, mapped back through whichever
 * PT_LOAD covers the address.  The symbol COUNT is the awkward part, because
 * nothing states it; DT_HASH's second word is nchain, which is the number of
 * .dynsym entries, and that is where every implementation gets it. */
struct shsym {
	char	 name[256];
	uint32_t size;
	int	 isobj;		/* STT_OBJECT: a candidate for R_VAX_COPY */
};

static struct shsym *Shsym;
static long	     Nshsym;

/* Map a virtual address to a file offset through the program headers.  Returns
 * -1 (a distinct failure, NOT offset 0) if no PT_LOAD segment covers the
 * address or that segment does not itself lie inside the file -- so a caller
 * can tell "not mapped" from a legitimate offset 0, and every returned offset
 * is guaranteed to index within d[0..n). */
static long
sh_addr2off(const unsigned char *d, long n, uint32_t addr)
{
	long phoff = (long)vo_le32(d + 28), i;
	int phnum = (int)vo_le16(d + 44), phent = (int)vo_le16(d + 42);

	for (i = 0; i < phnum; i++) {
		long p = phoff + i * phent;
		uint32_t ty, off, va, fsz;

		if (p + VO_PHDRSZ > n)
			break;

		ty = vo_le32(d + p);
		off = vo_le32(d + p + 4);
		va = vo_le32(d + p + 8);
		fsz = vo_le32(d + p + 16);

		if ((long)off + fsz > n)	/* segment not wholly in the file */
			continue;

		if (ty == 1 && addr >= va && addr - va < fsz)
			return (long)off + (addr - va);
	}

	return -1;
}

static void
load_shlib(const char *path, const char *want)
{
	struct stat sb;
	FILE *f = fopen(path, "rb");
	unsigned char *d;
	long n, phoff, i, dynoff = 0, dynsz = 0, nsym = 0;
	uint32_t symtab = 0, strtab = 0, hash = 0, soname = 0;
	long symoff, stroff, hashoff;
	int phnum, phent;

	if (!f)
		die("%s: %s", path, strerror(errno));

	if (stat(path, &sb) != 0)
		die("%s: %s", path, strerror(errno));

	n = (long)sb.st_size;
	d = malloc((size_t)(n ? n : 1));

	if (!d || fread(d, 1, (size_t)n, f) != (size_t)n)
		die("%s: read failed", path);

	fclose(f);

	if (n < VO_EHDRSZ || memcmp(d, "\177ELF", 4) || d[4] != 1 || d[5] != 1)
		die("%s: not an ELF32 little-endian file", path);

	if (vo_le16(d + 16) != 3)	/* ET_DYN */
		die("%s: not a shared object", path);

	phoff = (long)vo_le32(d + 28);
	phnum = (int)vo_le16(d + 44);
	phent = (int)vo_le16(d + 42);

	for (i = 0; i < phnum; i++) {
		long p = phoff + i * phent;

		if (p + VO_PHDRSZ <= n && vo_le32(d + p) == 2) { /* PT_DYNAMIC */
			dynoff = (long)vo_le32(d + p + 4);
			dynsz = (long)vo_le32(d + p + 16);
		}
	}

	if (!dynsz)
		die("%s: no PT_DYNAMIC", path);
	if (dynoff < 0 || dynsz < 0 || dynoff + dynsz > n)
		die("%s: PT_DYNAMIC lies outside the file", path);

	for (i = 0; i + 8 <= dynsz; i += 8) {
		uint32_t tag = vo_le32(d + dynoff + i);
		uint32_t val = vo_le32(d + dynoff + i + 4);

		if (!tag)
			break;
		else if (tag == 4)  hash = val;
		else if (tag == 5)  strtab = val;
		else if (tag == 6)  symtab = val;
		else if (tag == 14) soname = val;
	}

	if (!symtab || !strtab || !hash)
		die("%s: no dynamic symbol table", path);

	symoff = sh_addr2off(d, n, symtab);
	stroff = sh_addr2off(d, n, strtab);
	hashoff = sh_addr2off(d, n, hash);
	if (symoff < 0 || stroff < 0 || hashoff < 0 || hashoff + 8 > n)
		die("%s: a dynamic table address is not mapped in the file", path);
	nsym = (long)vo_le32(d + hashoff + 4); /* nchain */

	for (i = 1; i < nsym; i++) {
		long e = symoff + i * VO_ELFSYMSZ;
		uint32_t strx;
		long at;
		struct shsym *s;

		if (e < 0 || e + VO_ELFSYMSZ > n) /* bound BEFORE reading d + e */
			break;

		strx = vo_le32(d + e);

		if (!vo_le16(d + e + 14))
			continue;	/* SHN_UNDEF: the library wants it too */

		/* the name offset is untrusted and the string may not be
		 * terminated within the file: bound it and copy safely, rather
		 * than let snprintf("%s") walk off the end of the image. */
		at = stroff + (long)strx;

		if (stroff < 0 || at < 0 || at >= n)
			continue;

		Shsym = realloc(Shsym, (size_t)(Nshsym + 1) * sizeof *Shsym);

		if (!Shsym)
			die("out of memory");

		s = &Shsym[Nshsym++];
		{
			size_t m = (size_t)(n - at);

			if (m > sizeof s->name - 1)
				m = sizeof s->name - 1;

			memcpy(s->name, d + at, m);
			s->name[m] = 0;	/* the string's own NUL, if any, ends it */
		}
		s->size = vo_le32(d + e + 8);
		s->isobj = (d[e + 12] & 0xf) == 1;	/* STT_OBJECT */
	}

	/* DT_NEEDED must name the library the way the LIBRARY names itself,
	 * not the way this command line found it: the path here is a build-
	 * time detail and the SONAME is what the loader will search for. */
	if (Nneeded >= 32)
		die("too many libraries");
	else if (soname && stroff >= 0 && (long)stroff + soname < n) {
		char sn[256];
		long at = stroff + (long)soname;
		size_t m = (size_t)(n - at);

		if (m > sizeof sn - 1)
			m = sizeof sn - 1;

		memcpy(sn, d + at, m);
		sn[m] = 0;
		Needed[Nneeded++] = strdup(sn);
	} else
		Needed[Nneeded++] = strdup(want);

	free(d);
}

/* Does any library on the command line define this?  Called for symbols that
 * are still undefined after every object and archive has been read. */
static struct shsym *
shlib_find(const char *name)
{
	long i;

	for (i = 0; i < Nshsym; i++)
		if (!strcmp(Shsym[i].name, name))
			return &Shsym[i];

	return NULL;
}

static void
load_file(const char *path)
{
	struct stat sb;
	FILE *f = fopen(path, "rb");
	unsigned char *d;
	long n;

	if (!f || stat(path, &sb) != 0)
		die("%s: %s", path, strerror(errno));

	n = (long)sb.st_size;
	d = malloc((size_t)(n ? n : 1));

	if (!d || fread(d, 1, (size_t)n, f) != (size_t)n)
		die("%s: read failed", path);

	fclose(f);

	if (n >= 8 && !memcmp(d, AR_MAGIC, AR_SMAGIC))
		load_archive(d, n, path);
	else
		load_object(d, n, path);

	free(d);
}

/* ------------------------------------------------------------- relocation */

static uint32_t Tsize, Dsize, Bsize, Tbase, Dstart;

/* --universe=NAME (-u): the runtime universe.  ld stamps its id into the image
 * as the absolute symbol __univ, which the universal libc reads at run time to
 * dispatch the few calls whose ABI moved between releases.  There are no
 * per-universe libraries.  Universe == -1 means no universe was selected. */
static long Universe = -1;
static long Univ_round = 0;	/* the target era's data-page mask, for NATIVE output */

/* --std=NAME: the data-page rounding the INPUT objects were assembled from --
 * an object-format property that must match the vax11-as --std that produced
 * them (see obj_dorg).  0 = 4.x (data follows text; what our as emits by
 * default); 0x1FF = 32V/System III; 0x3FF = 3BSD.  Distinct from --universe:
 * you can link modern (round 0) objects for any runtime universe. */
static long Datbase_mask;

/* the shared universe table (src/common/universes.tsv), projected to what ld
 * needs: the __univ id and the input rounding mask, per canonical name. */
static const struct univrec { const char *name; long id, round; } Univ[] = {
#define X(n, id, k, f, r, d) { n, id, r },
	UNIVERSE_TABLE(X)
#undef X
};
static const struct { const char *alias, *canon; } UnivAlias[] = {
#define X(a, c) { a, c },
	UNIVERSE_ALIASES(X)
#undef X
};

/* Resolve a universe name (canonical or a period/historical alias); die if
 * unknown.  --universe and --std both look up here, taking .id / .round. */
static const struct univrec *
univ_find(const char *name)
{
	const char *canon = name;
	size_t i;

	for (i = 0; i < sizeof UnivAlias / sizeof *UnivAlias; i++)
		if (!strcmp(name, UnivAlias[i].alias)) {
			canon = UnivAlias[i].canon;
			break;
		}
	for (i = 0; i < sizeof Univ / sizeof *Univ; i++)
		if (!strcmp(canon, Univ[i].name))
			return &Univ[i];
	die("unknown universe '%s' (see: vax11-universe --list)", name);
	return NULL; /* unreached */
}

/* Where a segment-relative reference in object `o' should now point.  Each
 * object's text moved by a different amount, and its data by another -- which
 * is the entire content of a non-external relocation. */
/* Where object `o' itself thinks its data segment begins.
 *
 * 4.x lays data immediately after text, so the origin is a_text and nothing
 * more is needed.  The pre-4.0 layout that 32V, System III and 3BSD use does
 * NOT: as rounds the data origin up to a data page first -- 512 bytes for 32V
 * and System III, 1024 for 3BSD -- and every data address inside the object is
 * expressed from that rounded origin.  Subtracting a_text instead leaves the
 * padding in the answer, which puts every data reference (round(text) - text)
 * bytes too high.  A `write(1, "hi\n", 3)' then hands the kernel a pointer
 * into the middle of the data segment and prints whatever is there: the
 * program runs, exits 0, and is wrong.
 *
 * Both eras write magic 0410, so the object cannot say which rounding it
 * used.  --std= selects it, exactly as it does for the assembler that produced
 * the object; the default is the 4.x behaviour and no rounding.
 */
static uint32_t
obj_dorg(const struct obj *o)
{
	return Datbase_mask
		       ? (uint32_t)(((long)o->e.text + Datbase_mask) & ~Datbase_mask)
		       : o->e.text;
}

static uint32_t
seg_delta(const struct obj *o, uint32_t symnum)
{
	/* Mask N_EXT off first.  For a segment relocation, symnum holds the
	 * segment type, and as sets N_EXT in it when the symbol it resolved was
	 * a .globl -- so a reference to a global defined in the same object
	 * arrives as N_DATA|N_EXT, which is 7, not 6.  Testing the raw value
	 * sent it to the default and moved a DATA reference by nothing, which
	 * resolves it to the same offset in TEXT: crt0's `movl r0,_environ'
	 * wrote the environment pointer over main's entry mask.
	 *
	 * The same mistake in the a.out-to-ELF converter is fixed in
	 * vaxelfw.h; this is the a.out linker's own copy of it. */
	switch (symnum & VO_N_TYPE) {
	case VO_N_TEXT: return o->tbase;
	case VO_N_DATA: return o->dbase - obj_dorg(o);
	case VO_N_BSS:  return o->bbase - obj_dorg(o) - o->e.data;
	default:	return 0;
	}
}

static void
relocate(struct obj *o, unsigned char *seg, long segoff, long relbase,
	 uint32_t rsize, uint32_t addrbase)
{
	uint32_t i;

	for (i = 0; i + VO_RELSZ <= rsize; i += VO_RELSZ) {
		struct vo_reloc r;
		unsigned char *p;
		uint32_t val;
		int nb;

		vo_reloc_at(o->d, relbase + i, &r);
		nb = 1 << r.length;

		if ((long)r.address + nb > segoff)
			continue;

		p = seg + r.address;

		if (r.extern_) {
			struct vo_sym s;
			int g;

			/* Under -r the reference stays external: the record is
			 * carried out with its symbol renumbered, and the bytes
			 * keep their addend so the next link can add to it.
			 *
			 * But a PC-RELATIVE addend is tied to where the field
			 * sits.  The assembler stored -(r_address + size), and
			 * -r has just moved the field by the segment base, so
			 * the addend has to move with it or the next link
			 * resolves short by exactly that distance.  This is the
			 * same bias trap as the direct path, one link later --
			 * and it is quieter, because the intermediate object
			 * looks perfectly well formed. */
			if (Rflag) {
				if (r.pcrel && addrbase) {
					uint32_t a = (nb == 4)   ? vo_le32(p)
						     : (nb == 2) ? vo_le16(p)
								 : p[0];

					a -= addrbase;

					if (nb == 4)
						ple32(p, a);
					else if (nb == 2)
						p[0] = (unsigned char)a,
						p[1] = (unsigned char)(a >> 8);
					else
						p[0] = (unsigned char)a;
				}

				continue;
			}

			if (!vo_sym_at(o->d, o->n, &o->e, (long)r.symbolnum, &s)
			    || !s.name[0])
				continue;

			g = find_gsym(s.name);

			if (g < 0 || !Gsym[g].defined) {
				fprintf(stderr, "%s: %s: undefined symbol %s\n",
					Prog, o->name, s.name);
				Errors++;
				continue;
			}

			val = Gsym[g].value;
		}
		else
			val = seg_delta(o, r.symbolnum);

		/* a.out relocation is ADDITIVE: the addend already sits in the
		 * bytes, so this reads and adds rather than replacing. */
		if (nb == 4)
			val += vo_le32(p);
		else if (nb == 2)
			val += vo_le16(p);
		else
			val += p[0];

		/* The pc bias is ALREADY in the addend: the assembler stored
		 * S_assumed(0) - (r_address + size), so the field is correct
		 * for an object loaded at 0.  What has to come off is not the
		 * location's address but the distance the location MOVED, which
		 * is the base its segment was placed at.  Subtracting `at + nb'
		 * instead double-counts the bias -- the result still looks like
		 * a plausible displacement, and lands short of the target by
		 * exactly the field's own offset. */
		if (r.pcrel)
			val -= addrbase;

		if (nb == 4)
			ple32(p, val);
		else if (nb == 2)
			p[0] = (unsigned char)val, p[1] = (unsigned char)(val >> 8);
		else
			p[0] = (unsigned char)val;
	}
}

/* ------------------------------------------------------------ ELF linking
 *
 * Only what an ET_REL from vax11-objcopy needs: merge .text, .data and .bss by
 * flag, resolve, apply RELA, and write an ET_EXEC with one PT_LOAD.  No dynamic
 * section, no GOT or PLT, no versioning -- a static executable and nothing
 * more, which is what can be tested end to end today.
 *
 * The differences from the a.out path that actually bite:
 *
 *   sections   are found by FLAG, not by header field.  An object may carry
 *              .rodata, or several .text pieces, and the segment sizes are sums
 *              rather than three numbers read out of a header.
 *   addends    are in the RECORD, not the bytes.  So relocation writes rather
 *              than adds -- reading the field and adding, as a.out requires,
 *              would count an addend that is not there and land somewhere
 *              plausible.
 *   symbols    carry their section index, so a symbol's final address is its
 *              value plus wherever THAT section landed -- per section, not per
 *              segment.
 */
#define ER_NONE 0
#define ER_32	1
#define ER_16	2
#define ER_8	3
#define ER_PC32 4
#define ER_PC16 5
#define ER_PC8	6

struct esec {
	int	 obj, idx;
	uint32_t addr; /* where this section landed */
};

static struct esec Esec[4096];
static int	   Nesec;

static long
esec_find(int obj, int idx)
{
	int i;

	for (i = 0; i < Nesec; i++)
		if (Esec[i].obj == obj && Esec[i].idx == idx)
			return i;

	return -1;
}

static uint32_t
elf_symaddr(struct obj *o, int oi, long si, int *ok)
{
	const unsigned char *p = o->d + o->e.symoff + si * VO_ELFSYMSZ;
	uint32_t val = vo_le32(p + 4);
	int shndx = (int)vo_le16(p + 14);
	long k;

	*ok = 1;

	if (shndx == VO_SHN_ABS)
		return val;

	if (shndx == VO_SHN_UNDEF || shndx == (int)VO_SHN_COMMON) {
		/* A common resolves exactly like an undefined reference: to
		 * the address the LINK assigned, in the storage grown after
		 * bss.  Falling through to the section arithmetic below
		 * instead computed st_value -- the alignment -- plus a
		 * nonsense section base, which is the address every common
		 * reference once pointed at. */
		struct vo_sym sy;
		int g;

		if (!vo_sym_at(o->d, o->n, &o->e, si, &sy) || !sy.name[0]) {
			*ok = 0;
			return 0;
		}

		g = find_gsym(sy.name);

		if (g < 0 || !Gsym[g].defined) {
			fprintf(stderr, "%s: %s: undefined symbol %s\n", Prog,
				o->name, sy.name);
			Errors++;
			*ok = 0;
			return 0;
		}

		return Gsym[g].value;
	}

	k = esec_find(oi, shndx);
	return val + (k >= 0 ? Esec[k].addr : 0);
}

/* ---- the dynamic trailer -------------------------------------------------
 *
 * .dynstr, .dynsym, .hash and .dynamic, built as one buffer appended after the
 * text and data so everything in it has a real load address.  It is built in
 * one place because the four are circular: .dynamic names the addresses of the
 * other three, .hash is sized from .dynsym, and .dynsym indexes into .dynstr.
 * Computing that inline beside the program headers was already at its limit
 * with two sections.
 *
 * The symbols here are the ones this image EXPORTS.  Nothing is imported yet
 * -- every reference is still bound at link time -- so a correct .dynsym must
 * not change what the program does, which is exactly what makes it testable
 * before a loader is involved. */
struct dynimg {
	unsigned char *b;
	long n;			/* image size + trailer, i.e. the new end */
	long stroff, strsz;	/* offsets are from the start of the image:  */
	long symoff, symn;	/* add base for an address, fileoff for a    */
	long hashoff, hashsz;	/* file position                             */
	long relaoff, relan;	/* .rela.plt: one R_VAX_JMP_SLOT per import  */
	long dynrel, dynreln;	/* .rela.dyn: R_VAX_GLOB_DAT per data import */
	long pltoff, pltn;	/* PLT0 plus one entry per import            */
	long gotoff, gotn;	/* three reserved slots, then one per import */
	long intoff, intsz;	/* the PT_INTERP string, inside the segment  */
	long dynoff, dynn;
	int  got[8192];		/* by global index: PLT GOT slot, or -1      */
	int  dgot[8192];	/* by global index: data GOT slot, or -1     */
	int  nimp, ndat;
};

/* The System V hash, unchanged since the gABI.  This is the function ld.elf_so
 * computes when it looks a name up, so it is not ours to choose. */
static uint32_t
elf_hash(const char *s)
{
	uint32_t h = 0, g;

	while (*s) {
		h = (h << 4) + (unsigned char)*s++;

		if ((g = h & 0xf0000000) != 0)
			h ^= g >> 24;

		h &= ~g;
	}

	return h;
}

#define DYNSTR_CAP 65536	/* .dynstr capacity; a link needing more is rejected */
static long
dyn_str(char *str, long cap, long *strn, const char *name)
{
	long at = *strn;
	long len = (long)strlen(name) + 1;

	if (at < 0 || len > cap - at)		/* reject rather than overrun */
		die("dynamic string table overflow");
	memcpy(str + at, name, (size_t)len);
	*strn = at + len;
	return at;
}

#define DALIGN(n) (((n) + 3L) & ~3L)

/* The VAX PLT and GOT, as read off NetBSD 10/vax /bin/echo rather than from
 * memory.  Every number below was decoded from that file's bytes and checked
 * against what its own .rela.plt says.
 *
 * PLT0 (12 bytes):
 *	dd ef <d32>	pushl L^(GOT+4)   -- the loader's object pointer
 *	17 ff <d32>	jmp @L^(GOT+8)	  -- the binder
 *
 * PLTn (12 bytes):
 *	fc 0f		.word 0x0ffc	  -- a VAX ENTRY MASK, saving r2-r11
 *	16 ef <d32>	jsb PLT0
 *	<d32>		this entry's byte offset into .rela.plt
 *
 * The entry mask is the part that explains the whole design.  A call site does
 * not jump to the PLT entry, it CALLS it: `fb <n> ff <d32>' -- calls $n,
 * @L^(GOT slot).  calls reads a two-byte register mask at its target, so a PLT
 * entry has to look like an ordinary procedure.  The GOT slot starts out
 * holding the address of the PLT entry, so the first call lands in the stub,
 * jsb's to PLT0, and reaches the binder with a return address that points at
 * the .rela.plt offset in the last four bytes.  The binder resolves, writes the
 * real address into the GOT slot, and every later call goes straight there --
 * the stub is bypassed rather than rewritten.
 *
 * GOT[0] is &_DYNAMIC, GOT[1] and GOT[2] are the loader's to fill in. */
#define PLT_ENTSZ 12
#define GOT_RESV  3		/* _DYNAMIC, object, binder */
#define R_VAX_GLOB_DAT 20	/* observed: 0x14 in .rela.dyn */
#define R_VAX_JMP_SLOT 21	/* observed: 0x15 in .rela.plt */
#define R_VAX_COPY     19	/* observed: 0x13 */
#define R_VAX_RELATIVE 22	/* observed: 0x16 in libc.so.12's .rela.dyn */

static void
build_dyn(struct dynimg *d, long imgsz, uint32_t base, unsigned char *img)
{
	int	  i, k, nsym = 1, nbucket;
	long	  strn = 1, ndyn = 0, needoff[32], sonoff = 0;
	/* at most one entry per global; sized to the Gsym table (which caps
	 * Ngsym), so a valid large link cannot overrun them. */
	int	  impsym[GSYM_CAP], impg[GSYM_CAP], datsym[GSYM_CAP], datg[GSYM_CAP];
	int	  copysym[GSYM_CAP], copyg[GSYM_CAP], ncopy = 0;
	unsigned char *rela, *plt, *got;
	uint32_t  gotaddr, pltaddr;
	char	 *str;
	uint32_t *bucket, *chain;
	unsigned char *sym, *hash, *dyn, *dynr;

	memset(d, 0, sizeof *d);

	/* Sized generously and once: the whole trailer is small next to the
	 * image, and growing it later would mean re-deriving every offset. */
	str = calloc(1, DYNSTR_CAP);
	sym = calloc((size_t)Ngsym + 1, VO_ELFSYMSZ);

	if (!str || !sym)
		die("out of memory");

	for (i = 0; i < Ngsym; i++)
		d->got[i] = d->dgot[i] = -1;

	/* Imports first, so their dynsym indices are small and stable: the
	 * .rela.plt entries name them by index, and putting them ahead of the
	 * exports keeps that numbering independent of how much this image
	 * happens to define. */
	for (i = 0; i < Ngsym; i++) {
		unsigned char *e;

		if (Gsym[i].defined || Gsym[i].common)
			continue;

		e = sym + (long)nsym * VO_ELFSYMSZ;
		ple32(e, (uint32_t)dyn_str(str, DYNSTR_CAP, &strn, Gsym[i].name));
		ple32(e + 4, 0);		/* the loader supplies it */
		ple32(e + 8, 0);
		e[12] = (1 << 4);		/* STB_GLOBAL, STT_NOTYPE */
		e[14] = 0; e[15] = 0;		/* SHN_UNDEF: an import */
		d->got[i] = GOT_RESV + d->nimp;
		impsym[d->nimp] = nsym;
		impg[d->nimp] = i;
		d->nimp++;

		/* A second slot, after every PLT slot, for imports whose
		 * address is taken.  Separate because the two are resolved
		 * differently: the PLT slot may be bound lazily and starts out
		 * naming a stub, while a GLOB_DAT slot must hold the real
		 * address before the program's first instruction. */
		if (Gsym[i].dataref) {
			datsym[d->ndat] = nsym;
			datg[d->ndat] = i;
			d->ndat++;
		}

		nsym++;
	}

	for (i = 0; i < Ngsym; i++) {
		unsigned char *e;

		if (!Gsym[i].defined || Gsym[i].common)
			continue;

		e = sym + (long)nsym * VO_ELFSYMSZ;
		ple32(e, (uint32_t)dyn_str(str, DYNSTR_CAP, &strn, Gsym[i].name));
		ple32(e + 4, Gsym[i].value);
		ple32(e + 8, Gsym[i].size);
		e[12] = (1 << 4);	/* STB_GLOBAL, STT_NOTYPE */
		e[13] = 0;		/* st_other */

		/* SHN_ABS, because the output carries no section table for a
		 * st_shndx to point at.  Saying ABS is the truth about a value
		 * that is already final; saying 1 would name a section that is
		 * not there. */
		e[14] = 0xf1; e[15] = 0xff;

		/* A copied object is exported AND relocated: the loader has to
		 * find it here by name, and then fill it from the library. */
		if (Gsym[i].copyrel) {
			copysym[ncopy] = nsym;
			copyg[ncopy] = i;
			ncopy++;
		}

		nsym++;
	}

	/* The library names go into .dynstr HERE, before a single offset is
	 * computed from strn.  Appending them after that -- which is where
	 * they naturally want to live, next to the DT_NEEDED tags that use
	 * them -- silently grows the string table past .dynsym's start, and
	 * the symbol table then lands on top of the names.  The failure is
	 * quiet: the file loads, and DT_NEEDED reads back a one-letter
	 * library. */
	for (k = 0; k < Nneeded; k++)
		needoff[k] = dyn_str(str, DYNSTR_CAP, &strn, Needed[k]);

	/* Into .dynstr with everything else, and BEFORE any offset is taken
	 * from strn -- the same trap the library names fell into. */
	if (Soname)
		sonoff = dyn_str(str, DYNSTR_CAP, &strn, Soname);

	nbucket = nsym < 4 ? 1 : nsym / 4;
	bucket = calloc((size_t)nbucket, sizeof *bucket);
	chain = calloc((size_t)nsym, sizeof *chain);
	hash = calloc((size_t)(2 + nbucket + nsym), 4);
	/* One DT_NEEDED each, five fixed tags, five more when there is a PLT,
	 * and DT_NULL.  Sized with room to spare because overrunning this one
	 * corrupts the heap rather than producing a wrong file: the tags are
	 * written in several places and the count is easy to fall behind. */
	dyn = calloc((size_t)Nneeded + 16, 8);

	if (!bucket || !chain || !hash || !dyn)
		die("out of memory");

	/* Chained in reverse so walking a bucket yields ascending symbol
	 * indices, which is what every writer of this table produces. */
	for (i = nsym - 1; i >= 1; i--) {
		uint32_t h = elf_hash(str + vo_le32(sym + (long)i
						    * VO_ELFSYMSZ));

		chain[i] = bucket[h % (uint32_t)nbucket];
		bucket[h % (uint32_t)nbucket] = (uint32_t)i;
	}

	ple32(hash, (uint32_t)nbucket);
	ple32(hash + 4, (uint32_t)nsym);

	for (i = 0; i < nbucket; i++)
		ple32(hash + 8 + (long)i * 4, bucket[i]);

	for (i = 0; i < nsym; i++)
		ple32(hash + 8 + ((long)nbucket + i) * 4, chain[i]);

	d->stroff = DALIGN(imgsz);
	d->strsz = strn;
	d->symoff = DALIGN(d->stroff + strn);
	d->symn = nsym;
	d->hashoff = DALIGN(d->symoff + (long)nsym * VO_ELFSYMSZ);
	d->hashsz = (2 + (long)nbucket + nsym) * 4;
	d->relaoff = DALIGN(d->hashoff + d->hashsz);
	d->relan = d->nimp;
	d->dynrel = DALIGN(d->relaoff + d->relan * 12);
	d->dynreln = Nrelsite + d->ndat + ncopy;
	d->pltoff = DALIGN(d->dynrel + d->dynreln * 12);
	d->pltn = d->nimp ? d->nimp + 1 : 0;	/* PLT0 only if there is work */
	d->gotoff = DALIGN(d->pltoff + d->pltn * PLT_ENTSZ);
	d->gotn = d->nimp ? GOT_RESV + d->nimp + d->ndat : 0;
	d->intoff = DALIGN(d->gotoff + d->gotn * 4);
	d->intsz = Interp ? (long)strlen(Interp) + 1 : 0;
	d->dynoff = DALIGN(d->intoff + d->intsz);

	gotaddr = base + (uint32_t)d->gotoff;
	pltaddr = Pltva;

	if (d->pltn * PLT_ENTSZ > Pltres)
		die("internal: PLT outgrew its reservation");

	dynr = calloc((size_t)d->dynreln + 1, 12);
	rela = calloc((size_t)d->relan + 1, 12);
	plt = calloc((size_t)d->pltn + 1, PLT_ENTSZ);
	got = calloc((size_t)d->gotn + 1, 4);

	if (!rela || !plt || !got || !dynr)
		die("out of memory");

	/* The data slots sit past the PLT slots, so their index is fixed only
	 * once nimp is final -- which is why this is a second loop and not
	 * folded into the one that built .dynsym. */
	/* RELATIVE first: DT_RELACOUNT names a LEADING run, and a loader that
	 * trusts it stops looking after that many entries. */
	for (k = 0; k < Nrelsite; k++) {
		ple32(dynr + (long)k * 12, Relsite[k]);
		ple32(dynr + (long)k * 12 + 4, R_VAX_RELATIVE);
		ple32(dynr + (long)k * 12 + 8, 0);   /* the addend comes later */
	}

	for (k = 0; k < d->ndat; k++) {
		int slot = GOT_RESV + d->nimp + k;

		d->dgot[datg[k]] = slot;
		ple32(dynr + (long)(Nrelsite + k) * 12,
		      base + (uint32_t)d->gotoff + (uint32_t)slot * 4);
		ple32(dynr + (long)(Nrelsite + k) * 12 + 4,
		      ((uint32_t)datsym[k] << 8) | R_VAX_GLOB_DAT);
		ple32(dynr + (long)(Nrelsite + k) * 12 + 8, 0);
	}

	/* R_VAX_COPY names the address of OUR copy, not a GOT slot: the loader
	 * writes st_size bytes there, so r_offset is the object itself. */
	for (k = 0; k < ncopy; k++) {
		unsigned char *e = dynr + (Nrelsite + (long)d->ndat + k) * 12;

		ple32(e, Gsym[copyg[k]].value);
		ple32(e + 4, ((uint32_t)copysym[k] << 8) | R_VAX_COPY);
		ple32(e + 8, 0);
	}

	if (d->nimp) {
		/* PLT0.  Both displacements are measured from the address just
		 * past the operand, which is why each is +6 into its own
		 * instruction and not from the start of the entry. */
		plt[0] = 0xdd; plt[1] = 0xef;
		ple32(plt + 2, gotaddr + 4 - (pltaddr + 6));
		plt[6] = 0x17; plt[7] = 0xff;
		ple32(plt + 8, gotaddr + 8 - (pltaddr + 12));

		ple32(got, base + (uint32_t)d->dynoff);	  /* &_DYNAMIC */

		for (k = 0; k < d->nimp; k++) {
			unsigned char *e = plt + (long)(k + 1) * PLT_ENTSZ;
			uint32_t ea = pltaddr + (uint32_t)(k + 1) * PLT_ENTSZ;

			e[0] = 0xfc; e[1] = 0x0f;	/* entry mask */
			e[2] = 0x16; e[3] = 0xef;	/* jsb PLT0 */
			ple32(e + 4, pltaddr - (ea + 8));
			ple32(e + 8, (uint32_t)k * 12);

			/* The slot starts out pointing back at its own stub,
			 * which is what makes the first call reach the binder
			 * at all.  Zero here would be a jump to address 0. */
			ple32(got + (long)(GOT_RESV + k) * 4, ea);

			ple32(rela + (long)k * 12,
			      gotaddr + (uint32_t)(GOT_RESV + k) * 4);
			ple32(rela + (long)k * 12 + 4,
			      ((uint32_t)impsym[k] << 8) | R_VAX_JMP_SLOT);
			ple32(rela + (long)k * 12 + 8, 0);
		}
	}

	(void)impg;

	for (k = 0; k < Nneeded; k++) {
		ple32(dyn + ndyn * 8, 1);		/* DT_NEEDED */
		ple32(dyn + ndyn * 8 + 4, (uint32_t)needoff[k]);
		ndyn++;
	}

#define DT(t, v) do { ple32(dyn + ndyn * 8, (t)); \
		      ple32(dyn + ndyn * 8 + 4, (uint32_t)(v)); \
		      ndyn++; } while (0)
	DT(4, base + (uint32_t)d->hashoff);	/* DT_HASH   -- an address */
	DT(5, base + (uint32_t)d->stroff);	/* DT_STRTAB -- an address */
	DT(6, base + (uint32_t)d->symoff);	/* DT_SYMTAB -- an address */
	DT(10, d->strsz);			/* DT_STRSZ  -- a size     */
	DT(11, VO_ELFSYMSZ);			/* DT_SYMENT -- a size     */

	if (Soname)
		DT(14, sonoff);			/* DT_SONAME               */

	if (d->dynreln) {
		DT(7, base + (uint32_t)d->dynrel);	/* DT_RELA         */
		DT(8, d->dynreln * 12);			/* DT_RELASZ       */
		DT(9, 12);				/* DT_RELAENT      */

		if (Nrelsite)
			DT(0x6ffffff9, Nrelsite);	/* DT_RELACOUNT    */
	}

	if (d->nimp) {
		DT(3, gotaddr);			/* DT_PLTGOT               */
		DT(2, d->relan * 12);		/* DT_PLTRELSZ             */
		DT(20, 7);			/* DT_PLTREL = DT_RELA     */
		DT(23, base + (uint32_t)d->relaoff);	/* DT_JMPREL       */
		DT(21, 0);			/* DT_DEBUG, the loader's  */
	}

	DT(0, 0);				/* DT_NULL                 */
#undef DT

	d->dynn = ndyn;
	d->n = d->dynoff + ndyn * 8;
	d->b = calloc(1, (size_t)(d->n - imgsz));

	if (!d->b)
		die("out of memory");

	/* One buffer covering everything past the image, so the writer appends
	 * it whole rather than tracking four separate holes. */
	memcpy(d->b + d->stroff - imgsz, str, (size_t)d->strsz);
	memcpy(d->b + d->symoff - imgsz, sym, (size_t)nsym * VO_ELFSYMSZ);
	memcpy(d->b + d->hashoff - imgsz, hash, (size_t)d->hashsz);
	memcpy(d->b + d->relaoff - imgsz, rela, (size_t)(d->relan * 12));
	memcpy(d->b + d->dynrel - imgsz, dynr, (size_t)(d->dynreln * 12));
	if (d->pltn)
		memcpy(img + (Pltva - base), plt,
		       (size_t)(d->pltn * PLT_ENTSZ));
	memcpy(d->b + d->gotoff - imgsz, got, (size_t)(d->gotn * 4));

	if (d->intsz)
		memcpy(d->b + d->intoff - imgsz, Interp, (size_t)d->intsz);

	memcpy(d->b + d->dynoff - imgsz, dyn, (size_t)(ndyn * 8));

	free(str); free(sym); free(bucket); free(chain); free(hash); free(dyn);
	free(rela); free(plt); free(got); free(dynr);
}

/* An imported symbol's GOT slot, or -1.  Imports exist only when there is a
 * library to import from, which is why every caller checks d->nimp first. */
static int
elf_import(struct obj *o, long si, struct dynimg *d)
{
	struct vo_sym sy;
	int g;

	if (!d->nimp || !vo_sym_at(o->d, o->n, &o->e, si, &sy) || !sy.name[0])
		return -1;

	g = find_gsym(sy.name);

	if (g < 0 || Gsym[g].defined || Gsym[g].common)
		return -1;

	return d->got[g];
}

/* The data GOT slot for an import whose address is taken, or -1. */
static int
elf_dimport(struct obj *o, long si, struct dynimg *d)
{
	struct vo_sym sy;
	int g;

	if (!d->ndat || !vo_sym_at(o->d, o->n, &o->e, si, &sy) || !sy.name[0])
		return -1;

	g = find_gsym(sy.name);
	return g < 0 ? -1 : d->dgot[g];
}

static int
elf_link(void)
{
	struct dynimg d;
	/* A shared object is loaded wherever the loader likes, so it is linked
	 * at zero and every address in it is an offset from its own base.  An
	 * executable keeps a page below it unmapped so a null dereference
	 * faults; a library cannot reserve that, and does not need to -- the
	 * executable it is loaded beside already did. */
	int dynout = Nneeded || Shared;
	int nph = 2 + (dynout ? 1 : 0) + (Interp && !Shared ? 1 : 0);

	/* The ELF header and the program headers are part of the mapped image,
	 * and the text starts after them.  That is not decoration: a loader
	 * mmaps a segment, so p_offset and p_vaddr have to agree modulo
	 * p_align, and putting the text at a round 0x1000 while its file
	 * offset is 84 breaks that.  Mapping from file offset 0 makes the
	 * difference exactly 0x1000 for every segment at once.
	 *
	 * apsim reads segments rather than mapping them and never minded, so
	 * nothing here caught it -- it would have failed first against a real
	 * kernel or ld.elf_so. */
	long fileoff = VO_EHDRSZ + (long)VO_PHDRSZ * nph;
	uint32_t addr = (Shared ? 0 : ELF_PAGE) + (uint32_t)fileoff;
	uint32_t datava = 0;
	long relidx = 0;
	int i, j;
	unsigned char *img;
	long imgsz;
	uint32_t base = addr, bsssz = 0, entry = 0;
	FILE *out;

	/* Place every allocated section, EXECUTABLE FIRST so the text is one run
	 * and the entry point is the start of the image.  j==0 selects the
	 * executable pass; testing `j != !!(fl & EXECINSTR)` the other way
	 * round puts data first, which links and runs and executes data. */
	for (j = 0; j < 2; j++) {
		/* A page boundary between the text and the data, because they
		 * become separate PT_LOADs with different protections and a
		 * page can only be mapped one way.  ld.elf_so refuses a shared
		 * object that is one segment outright -- it opens the file and
		 * then reports it as NOT FOUND, which is a misleading enough
		 * message to be worth naming here.
		 *
		 * base - fileoff is already a multiple of VAX_PAGE, so rounding
		 * the address to a page rounds the file offset with it and the
		 * two stay congruent. */
		if (j == 1) {
			long u = 0;

			for (i = 0; i < Ngsym; i++)
				if (!Gsym[i].defined && !Gsym[i].common)
					u++;

			if (u) {
				addr = (addr + 3) & ~3u;
				Pltva = addr;
				Pltres = (u + 1) * PLT_ENTSZ;
				addr += (uint32_t)Pltres;
			}

			addr = (addr + ELF_PAGE - 1) & ~(uint32_t)(ELF_PAGE - 1);
			datava = addr;
		}

		for (i = 0; i < Nobj; i++) {
			struct obj *o = &Obj[i];
			long k;

			for (k = 0; k < o->e.shnum; k++) {
				long sh = o->e.shoff + k * o->e.shentsize;
				uint32_t fl, sz, ty;

				if (sh + VO_SHDRSZ > o->n)
					break;

				ty = vo_le32(o->d + sh + 4);
				fl = vo_le32(o->d + sh + 8);
				sz = vo_le32(o->d + sh + 20);

				if (!(fl & VO_SHF_ALLOC) || ty == VO_SHT_NOBITS)
					continue;

				if (j != !(fl & VO_SHF_EXECINSTR))
					continue;

				if (Nesec >= 4096)
					die("too many sections");

				Esec[Nesec].obj = i;
				Esec[Nesec].idx = (int)k;
				Esec[Nesec].addr = addr;
				Nesec++;
				addr += sz;
			}
		}

	}

	imgsz = (long)(addr - base);
	img = calloc(1, (size_t)(imgsz ? imgsz : 1));

	if (!img)
		die("out of memory");

	for (i = 0; i < Nesec; i++) {
		struct obj *o = &Obj[Esec[i].obj];
		long sh = o->e.shoff + (long)Esec[i].idx * o->e.shentsize;
		uint32_t off = vo_le32(o->d + sh + 16), sz = vo_le32(o->d + sh + 20);

		if ((long)off + (long)sz <= o->n)
			memcpy(img + (Esec[i].addr - base), o->d + off, (size_t)sz);
	}

	/* bss follows the loaded image */
	for (i = 0; i < Nobj; i++) {
		struct obj *o = &Obj[i];
		long k;

		for (k = 0; k < o->e.shnum; k++) {
			long sh = o->e.shoff + k * o->e.shentsize;
			uint32_t fl, ty, sz;

			if (sh + VO_SHDRSZ > o->n) /* untrusted shnum/shoff/shentsize */
				break;

			fl = vo_le32(o->d + sh + 8);
			ty = vo_le32(o->d + sh + 4);
			sz = vo_le32(o->d + sh + 20);

			if ((fl & VO_SHF_ALLOC) && ty == VO_SHT_NOBITS) {
				if (Nesec < 4096) {
					Esec[Nesec].obj = i;
					Esec[Nesec].idx = (int)k;
					Esec[Nesec].addr = addr + bsssz;
					Nesec++;
				}

				bsssz += sz;
			}
		}
	}

	/* Common blocks get storage after bss, in the order first seen --
	 * the same rule as the a.out path, which had this loop while this
	 * path did not.  Without it every ELF common was "defined" at its
	 * st_value, which is the ALIGNMENT: all of them at bss+4, all
	 * overlapping.  The failure was invisible to a test that stored one
	 * variable and read it back -- the same address served both -- and
	 * appeared the moment a second store landed in between. */
	for (i = 0; i < Ngsym; i++)
		if (!Gsym[i].defined && Gsym[i].common) {
			Gsym[i].value = addr + bsssz;
			bsssz += (Gsym[i].size + 3) & ~3u;
			Gsym[i].defined = 1;
		}

	/* every global's final address */
	for (i = 0; i < Nobj; i++) {
		struct obj *o = &Obj[i];
		long ns = vo_nsyms(&o->e), k;

		for (k = 0; k < ns; k++) {
			const unsigned char *p = o->d + o->e.symoff
						 + k * VO_ELFSYMSZ;
			struct vo_sym sy;
			int shndx = (int)vo_le16(p + 14), g, ok;

			if (shndx == VO_SHN_UNDEF
			    || shndx == (int)VO_SHN_COMMON /* allocated later,
							    * not defined here */
			    || !vo_sym_at(o->d, o->n, &o->e, k, &sy)
			    || !sy.name[0])
				continue;

			if (((p[12] >> 4) & 0xf) == 0)
				continue; /* local */

			g = find_gsym(sy.name);

			if (g < 0)
				continue;

			Gsym[g].value = elf_symaddr(o, i, k, &ok);
			Gsym[g].defined = 1;
		}
	}

	/* Which imports are referenced as data rather than called.  This has to
	 * be known before the layout is fixed -- a data reference needs its own
	 * GOT slot and an R_VAX_GLOB_DAT beside it, and both are sized into the
	 * trailer -- but it can only be learned from the relocations, which are
	 * applied after.  Hence a pre-pass that reads the same records and looks
	 * at nothing but the type and the symbol.
	 *
	 * Giving every import a data slot unconditionally would avoid this and
	 * still be correct, but it makes the loader resolve symbols nothing
	 * ever asks the address of, and it puts entries in .rela.dyn that no
	 * real linker would emit. */
	for (i = 0; (Nneeded || Shared) && i < Nobj; i++) {
		struct obj *o = &Obj[i];
		long k;

		for (k = 0; k < o->e.shnum; k++) {
			long sh = o->e.shoff + k * o->e.shentsize;
			uint32_t ty, off, sz, inf, toff;
			long tsh, r;

			if (sh + VO_SHDRSZ > o->n) /* untrusted shnum/shoff/shentsize */
				break;

			ty  = vo_le32(o->d + sh + 4);
			off = vo_le32(o->d + sh + 16);
			sz  = vo_le32(o->d + sh + 20);
			inf = vo_le32(o->d + sh + 28);

			if (ty != 4 || (long)inf >= o->e.shnum) /* SHT_RELA + valid link */
				continue;

			/* the linked section header (read AFTER the inf bound), and the
			 * reloc table itself, must lie within the file */
			tsh = o->e.shoff + (long)inf * o->e.shentsize;
			if (tsh + VO_SHDRSZ > o->n || (long)off + sz > o->n)
				continue;
			toff = vo_le32(o->d + tsh + 16);

			for (r = 0; r + 12 <= (long)sz; r += 12) {
				uint32_t roff = vo_le32(o->d + off + r);
				uint32_t rinf = vo_le32(o->d + off + r + 4);
				struct vo_sym sy;
				int g;

				/* Calls and address-taken references are BOTH
				 * R_VAX_PC32 -- vax11-as reaches a symbol via
				 * L^(pc) either way -- so the relocation type
				 * cannot tell them apart.  The opcode can:
				 * 0xfb is calls, 0x9f is pushal, and the
				 * opcode sits two bytes below the displacement
				 * for pushal (opcode, specifier, d32). */
				if (Shared && (int)(rinf & 0xff) == ER_32) {
					long t = esec_find(i, (int)inf);

					if (t >= 0 && Nrelsite
					    < (long)(sizeof Relsite
						     / sizeof *Relsite))
						Relsite[Nrelsite++] =
							Esec[t].addr + roff;
				}

				if ((int)(rinf & 0xff) != ER_PC32
				    || roff < 2
				    || (long)toff + roff > o->n /* bound the opcode peek */
				    || o->d[toff + roff - 2] != 0x9f)
					continue;

				if (!vo_sym_at(o->d, o->n, &o->e,
					       (long)(rinf >> 8), &sy)
				    || !sy.name[0])
					continue;

				g = find_gsym(sy.name);

				if (g >= 0 && !Gsym[g].defined && !Gsym[g].common)
					Gsym[g].dataref = 1;
			}
		}
	}

	/* Data objects a library defines are COPIED into this image rather
	 * than referenced where they live.  That is what R_VAX_COPY is for,
	 * and it exists because an executable's references to a data symbol
	 * are resolved at link time into fixed addresses -- there is no
	 * indirection to redirect later.  So the linker reserves space of the
	 * library's own st_size, resolves everything to THAT address, and the
	 * loader copies the library's initial contents in before the program
	 * starts.  Both definitions then exist and the library's own code,
	 * which reaches its copy through the GOT, is pointed at ours.
	 *
	 * Space comes out of the image rather than out of bss because the
	 * address has to be final before relocation, and bss is sized after.
	 * The cost is st_size zero bytes in the file per copied object, which
	 * for the stdio handles and errno is nothing worth a second pass.
	 *
	 * Only sized objects qualify.  A zero-size STT_OBJECT is a symbol the
	 * library did not say how big it was, and copying a guessed number of
	 * bytes is worse than leaving it as an ordinary import. */
	if (Nshsym) {
		long extra = 0;

		for (i = 0; i < Ngsym; i++) {
			struct shsym *sh;

			if (Gsym[i].defined || Gsym[i].common)
				continue;

			sh = shlib_find(Gsym[i].name);

			if (sh && sh->isobj && sh->size)
				extra += (long)((sh->size + 3) & ~3u);
		}

		if (extra) {
			unsigned char *nimg = realloc(img, (size_t)(imgsz + extra));

			if (!nimg)
				die("out of memory");

			img = nimg;
			memset(img + imgsz, 0, (size_t)extra);

			for (i = 0; i < Ngsym; i++) {
				struct shsym *sh;

				if (Gsym[i].defined || Gsym[i].common)
					continue;

				sh = shlib_find(Gsym[i].name);

				if (!sh || !sh->isobj || !sh->size)
					continue;

				Gsym[i].value = base + (uint32_t)imgsz;
				Gsym[i].defined = 1;
				Gsym[i].copyrel = 1;
				Gsym[i].size = sh->size;
				imgsz += (long)((sh->size + 3) & ~3u);
			}
		}
	}

	/* Now that the libraries have been read, an import that none of them
	 * defines is an error here rather than a load failure somewhere else.
	 * Only when a library was actually opened: -R names one without
	 * reading it, and refusing symbols on the strength of a string nobody
	 * checked would be worse than accepting them. */
	if (Nshsym) {
		for (i = 0; i < Ngsym; i++)
			if (!Gsym[i].defined && !Gsym[i].common
			    && !shlib_find(Gsym[i].name)) {
				fprintf(stderr, "%s: undefined symbol %s: no "
					"library on the command line defines "
					"it\n", Prog, Gsym[i].name);
				Errors++;
			}

		if (Errors)
			die("%d error%s", Errors, Errors == 1 ? "" : "s");
	}

	/* The dynamic trailer is built HERE, before relocation rather than
	 * beside the headers, because relocation needs the GOT's address: a
	 * call to an imported symbol is rewritten into a call through a GOT
	 * slot, and the slot has to exist first. */
	memset(&d, 0, sizeof d);
	relidx = 0;

	if (dynout)
		build_dyn(&d, imgsz, base, img);

	/* apply RELA */
	for (i = 0; i < Nobj; i++) {
		struct obj *o = &Obj[i];
		long k;

		for (k = 0; k < o->e.shnum; k++) {
			long sh = o->e.shoff + k * o->e.shentsize;
			uint32_t ty, off, sz, inf;
			long tgt, r;

			if (sh + VO_SHDRSZ > o->n) /* untrusted shnum/shoff/shentsize */
				break;

			ty  = vo_le32(o->d + sh + 4);
			off = vo_le32(o->d + sh + 16);
			sz  = vo_le32(o->d + sh + 20);
			inf = vo_le32(o->d + sh + 28);
			tgt = esec_find(i, (int)inf);

			if (ty != 4 || tgt < 0 || (long)off + sz > o->n) /* SHT_RELA, fits */
				continue;

			for (r = 0; r + 12 <= (long)sz; r += 12) {
				uint32_t roff = vo_le32(o->d + off + r);
				uint32_t rinf = vo_le32(o->d + off + r + 4);
				int32_t add = (int32_t)vo_le32(o->d + off + r + 8);
				uint32_t v, at;
				int rt = (int)(rinf & 0xff), ok, gslot;
				long si = (long)(rinf >> 8);

				at = Esec[tgt].addr + roff;

				/* r_offset is untrusted: the field it names must lie
				 * within the output image before any img[at-base...]
				 * read or write below (the import paths otherwise
				 * bound only the low side).  The 2-byte slack covers
				 * the opcode/specifier peeks at at-base-1/-2. */
				if (at < base + 2
				    || (long)(at - base) + 4 > (long)imgsz) {
					fprintf(stderr, "%s: %s: relocation offset "
						"out of range\n", Prog, o->name);
					Errors++;
					continue;
				}

				/* A reference to an imported symbol does not
				 * get a value patched into it -- it gets its
				 * ADDRESSING MODE changed.  vax11-as emits
				 * `calls $n,sym' as fb <n> ef <d32>, mode ef
				 * being L^(pc): the displacement names the
				 * callee.  Turning ef into ff makes it L^(pc)
				 * DEFERRED, so the displacement now names a
				 * cell holding the callee -- which is exactly
				 * what a GOT slot is.  The operand specifier
				 * sits one byte below the field the relocation
				 * points at. */
				if ((gslot = elf_import(o, si, &d)) >= 0) {
					/* An address taken rather than called:
					 * pushal L^(pc) becomes pushl L^(pc)
					 * naming the GOT slot -- opcode 0x9f to
					 * 0xdd, push the CONTENTS of the cell
					 * instead of its address.  Same idea as
					 * the call rewrite, one level up. */
					int dslot = elf_dimport(o, si, &d);

					if (dslot >= 0 && rt == ER_PC32
					    && at >= base + 2
					    && img[at - base - 1] == 0xef
					    && img[at - base - 2] == 0x9f) {
						img[at - base - 2] = 0xdd;
						ple32(img + (at - base),
						      base + (uint32_t)d.gotoff
						      + (uint32_t)dslot * 4
						      - (at + 4));
						continue;
					}

					if (rt != ER_PC32 || at <= base
					    || img[at - base - 1] != 0xef) {
						fprintf(stderr, "%s: %s: "
							"cannot import through "
							"this reference\n",
							Prog, o->name);
						Errors++;
						continue;
					}

					img[at - base - 1] = 0xff;
					ple32(img + (at - base),
					      base + (uint32_t)d.gotoff
					      + (uint32_t)gslot * 4 - (at + 4));
					continue;
				}

				v = elf_symaddr(o, i, si, &ok);

				if (!ok)
					continue;

				/* RELA: the addend is in the RECORD.  This
				 * writes; it does not add to the field, which
				 * is what the a.out path must do. */
				v += (uint32_t)add;

				if (rt == ER_PC32 || rt == ER_PC16 || rt == ER_PC8)
					v -= at;

				if (at < base || at - base + 4 > (uint32_t)imgsz)
					continue;

				/* A pointer stored in a shared library's data
				 * holds a link-time address, and the library
				 * is linked at zero, so at run time it is
				 * short by the load base until an
				 * R_VAX_RELATIVE tells the loader to add it.
				 * Only data: the VAX reaches everything
				 * through L^(pc), which is why a library's
				 * TEXT needs no relocation at all -- every one
				 * of libc.so.12's 1624 RELATIVE records lands
				 * in its data segment.
				 *
				 * This fills in the record the pre-pass
				 * reserved for the site.  The two walks visit
				 * the same records in the same order, so the
				 * running index lines up -- checked against
				 * the r_offset rather than assumed, because
				 * silently writing one relocation's addend
				 * into another's slot would produce a library
				 * that loads and misbehaves. */
				if (Shared && rt == ER_32 && relidx < Nrelsite) {
					unsigned char *e = d.b + d.dynrel
							 - imgsz + relidx * 12;

					if (Relsite[relidx] != at)
						die("internal: relocation "
						    "order changed at 0x%x", at);

					ple32(e + 8, v);
					relidx++;
				}

				if (rt == ER_32 || rt == ER_PC32)
					ple32(img + (at - base), v);
				else if (rt == ER_16 || rt == ER_PC16)
					img[at - base] = (unsigned char)v,
					img[at - base + 1] = (unsigned char)(v >> 8);
				else if (rt == ER_8 || rt == ER_PC8)
					img[at - base] = (unsigned char)v;
			}
		}
	}

	if (Entrysym) {
		int g = find_gsym(Entrysym);

		if (g < 0 || !Gsym[g].defined)
			die("-e %s: undefined", Entrysym);

		entry = Gsym[g].value;
	}
	else if (Shared)
		entry = 0;	/* a library is entered through its symbols */
	else
		entry = base;

	if (Errors)
		die("%d error%s", Errors, Errors == 1 ? "" : "s");

	{
		unsigned char eh[VO_EHDRSZ], ph[VO_PHDRSZ * 4];
		long trailer = dynout ? d.n - imgsz : 0;

		memset(eh, 0, sizeof eh);
		eh[0] = 0x7f;
		memcpy(eh + 1, "ELF", 3);
		eh[4] = eh[5] = eh[6] = 1;
		ple32(eh + 16, 2);	     /* ET_EXEC, as a 16-bit field */
		eh[16] = (unsigned char)(Shared ? 3 : 2); eh[17] = 0;
		eh[18] = VO_EM_VAX; eh[19] = 0;
		ple32(eh + 20, 1);
		ple32(eh + 24, entry);
		ple32(eh + 28, VO_EHDRSZ);   /* e_phoff */
		eh[40] = VO_EHDRSZ; eh[41] = 0;
		eh[42] = VO_PHDRSZ; eh[43] = 0;
		eh[44] = (unsigned char)nph; eh[45] = 0; /* e_phnum */
		eh[46] = VO_SHDRSZ; eh[47] = 0;

		memset(ph, 0, sizeof ph);
		{
			/* Two PT_LOADs, text then data.  The text one starts at
			 * file offset 0 so it carries the ELF header and the
			 * program headers, which is what makes p_offset and
			 * p_vaddr congruent for every segment at once.
			 *
			 * The data segment is rw-, not rwx.  What made that
			 * possible was noticing that only the PLT is ever
			 * jumped to: the symbol and string tables, the
			 * relocation tables, the GOT and .dynamic are data,
			 * so reserving space for the stubs after the text was
			 * enough.  Moving the read-only dynamic sections up
			 * there as well would need build_dyn to size the
			 * trailer before the data is placed and fill it after,
			 * and would buy nothing the hardware can see. */
			uint32_t dstart = datava ? datava - base : (uint32_t)imgsz;
			unsigned char *q = ph + VO_PHDRSZ;

			ple32(ph, 1);		     /* PT_LOAD, text */
			ple32(ph + 4, 0);
			ple32(ph + 8, base - (uint32_t)fileoff);
			ple32(ph + 12, base - (uint32_t)fileoff);
			ple32(ph + 16, (uint32_t)fileoff + dstart);
			ple32(ph + 20, (uint32_t)fileoff + dstart);
			ple32(ph + 24, 5);	     /* r-x */
			ple32(ph + 28, ELF_PAGE);

			ple32(q, 1);		     /* PT_LOAD, data */
			ple32(q + 4, (uint32_t)fileoff + dstart);
			ple32(q + 8, base + dstart);
			ple32(q + 12, base + dstart);
			ple32(q + 16, (uint32_t)(imgsz + trailer) - dstart);
			ple32(q + 20, (uint32_t)(imgsz + trailer) - dstart
			      + bsssz);
			ple32(q + 24, 6);	     /* rw: nothing here is code */
			ple32(q + 28, ELF_PAGE);
		}

		if (Interp && !Shared) {
			unsigned char *q = ph + (long)VO_PHDRSZ * (nph - 1);


			ple32(q, 3); /* PT_INTERP */
			ple32(q + 4, (uint32_t)(fileoff + d.intoff));
			ple32(q + 8, base + (uint32_t)d.intoff);
			ple32(q + 12, base + (uint32_t)d.intoff);
			ple32(q + 16, (uint32_t)d.intsz);
			ple32(q + 20, (uint32_t)d.intsz);
			ple32(q + 24, 4); /* r */
			ple32(q + 28, 1);
		}

		if (dynout) {
			unsigned char *q = ph + VO_PHDRSZ * 2;

			ple32(q, 2); /* PT_DYNAMIC */
			ple32(q + 4, (uint32_t)(fileoff + d.dynoff));
			ple32(q + 8, base + (uint32_t)d.dynoff);
			ple32(q + 12, base + (uint32_t)d.dynoff);
			ple32(q + 16, (uint32_t)(d.dynn * 8));
			ple32(q + 20, (uint32_t)(d.dynn * 8));
			ple32(q + 24, 6); /* rw */
			ple32(q + 28, 4);
		}

		out = fopen(Outname, "wb");

		if (!out)
			die("%s: %s", Outname, strerror(errno));

		fwrite(eh, 1, sizeof eh, out);
		fwrite(ph, 1, (size_t)VO_PHDRSZ * nph, out);
		fwrite(img, 1, (size_t)imgsz, out);

		if (dynout)
			fwrite(d.b, 1, (size_t)trailer, out);

		fclose(out);
		free(d.b);
		chmod(Outname, 0755);
	}

	free(img);
	return 0;
}

int
main(int argc, char **argv)
{
	int i, j;
	char libdir[16][256];
	int nlib = 0;
	unsigned char *text, *data;
	long toff = 0, doff = 0;
	FILE *out;
	uint32_t entry = 0;

	for (i = 1; i < argc; i++) {
		const char *a = argv[i];

		if (!strcmp(a, "-o") && i + 1 < argc)
			Outname = argv[++i];
		else if (!strcmp(a, "-e") && i + 1 < argc)
			Entrysym = argv[++i];
		else if (!strcmp(a, "-s"))
			Sflag = 1;
		else if (!strcmp(a, "-r"))
			Rflag = 1;
		else if (!strcmp(a, "-x") || !strcmp(a, "-X")) {
			/* discard local symbols.  vax11-ld's output symbol table
			 * is already globals-only (it emits Gsym[] and nothing
			 * else), so -x is the standing behaviour; accept it so
			 * 32V's `ld -x -r' per-object libc step runs verbatim. */
		}
		else if (!strcmp(a, "-shared"))
			Shared = 1;
		else if (!strcmp(a, "-soname") && i + 1 < argc)
			Soname = argv[++i];
		else if (!strcmp(a, "-dynamic-linker") && i + 1 < argc)
			Interp = argv[++i];
		else if (!strcmp(a, "-R") && i + 1 < argc) {
			if (Nneeded < 32)
				Needed[Nneeded++] = argv[++i];
			else
				die("too many -R");
		}
		else if (!strncmp(a, "--std=", 6))
			Datbase_mask = univ_find(a + 6)->round;
		else if (!strncmp(a, "--universe=", 11)) {
			const struct univrec *u = univ_find(a + 11);
			Universe = u->id; Univ_round = u->round;
		}
		else if ((!strcmp(a, "--universe") || !strcmp(a, "-u")) && i + 1 < argc) {
			const struct univrec *u = univ_find(argv[++i]);
			Universe = u->id; Univ_round = u->round;
		}
		else if (!strcmp(a, "-N")) {
			Omagic = 0407; Magic_explicit = 1; /* impure: data packed after text */
		}
		else if (!strcmp(a, "-n")) {
			Omagic = 0410; Magic_explicit = 1; /* read-only text; data next page */
		}
		else if (!strcmp(a, "-z")) {
			Omagic = 0413; Magic_explicit = 1; /* demand paged; text at file 1024 */
		}
		else if (!strncmp(a, "-L", 2) && nlib < 16)
			snprintf(libdir[nlib++], 256, "%s", a[2] ? a + 2 : argv[++i]);
		else if (!strncmp(a, "-l", 2)) {
			const char *nm = a[2] ? a + 2 : argv[++i];
			char path[PATH_MAX_ISH];
			int k, done = 0;

			/* A shared library wins over a static one in the same
			 * directory, which is what every ld does and what a
			 * caller who put both there means.  -static is not
			 * implemented; naming the .a directly still works. */
			for (k = 0; k < nlib && !done; k++) {
				struct stat sb;

				snprintf(path, sizeof path, "%s/lib%s.so",
					 libdir[k], nm);

				if (!stat(path, &sb)) {
					load_shlib(path, nm);
					done = 1;
				}
			}

			for (k = 0; k < nlib && !done; k++) {
				struct stat sb;

				snprintf(path, sizeof path, "%s/lib%s.a",
					 libdir[k], nm);

				if (!stat(path, &sb)) {
					load_file(path);
					done = 1;
				}
			}

			if (!done)
				die("-l%s: not found", nm);
		}
		else if (a[0] == '-')
			die("unknown option %s", a);
		else
			load_file(a);
	}

	if (!Nobj)
		die("no input objects");

	/* No universe on the command line?  Take the one vax11-universe activated
	 * in the environment.  An explicit --universe/-u always wins. */
	if (Universe < 0) {
		const char *e = getenv("VAX11_UNIVERSE");
		if (e && *e) {
			const struct univrec *u = univ_find(e);
			Universe = u->id; Univ_round = u->round;
		}
	}

	/* Stamp the universe in: __univ is an absolute symbol whose value IS the
	 * era id.  crt0 copies $__univ into a data cell the universal libc reads
	 * to dispatch the calls whose ABI moved.  A synthesized definition, so a
	 * reference relocates to the value directly; if an input object also
	 * defines it and disagrees, the image's format, libc and recorded
	 * identity would be at odds, so that is an error. */
	if (Universe >= 0) {
		int g = find_gsym("__univ");
		if (g >= 0 && Gsym[g].defined && (long)Gsym[g].value != Universe)
			die("__univ already defined as %u, --universe wants %ld",
			    Gsym[g].value, Universe);
		g = add_gsym("__univ");
		Gsym[g].defined = 1;
		Gsym[g].value = (uint32_t)Universe;
	}

	/* Convert the final image to the target era's NATIVE executable format.
	 * The universal objects all link at OMAGIC with BSD string-table symbols;
	 * the executable, though, must be what the target's own kernel loads and
	 * its own nm reads.  Magic and symbol shape moved together across the
	 * releases -- checked against each era's real /bin and its a.out.h:
	 *
	 *   sys3, svr2         OMAGIC 0407, 8-char inline-name symbols
	 *   32v (v7), 3bsd     NMAGIC 0410, 8-char inline-name symbols
	 *   4.0BSD and later   ZMAGIC 0413, string-table symbols (kept ever since)
	 *
	 * 4.0BSD is the divide: it brought demand paging and the flexible-name
	 * (n_strx) symbol table.  An explicit -N/-n/-z overrides the magic; a
	 * relocatable object (-r) is an intermediate and stays universal.  The
	 * data page is 512 for 32V/System III, 1024 for 3BSD and 4.x (Univ_round,
	 * below).  ELF universes never reach here -- elf_link() has returned. */
	if (Universe >= 0 && !Magic_explicit && !Rflag) {
		if (Universe <= UNIV_SVR2)		/* System III (3), V.2 (5) */
			Omagic = 0407;
		else if (Universe < UNIV_BSD40)		/* V7/32V (7), 3BSD (30) */
			Omagic = 0410;
		else					/* 4.0BSD and everything after */
			Omagic = 0413;
		Sys3syms = (Universe < UNIV_BSD40);

		/* NetBSD 1.2-1.5 and OpenBSD 2.7-5.3 shipped a.out on the VAX,
		 * but not the plain 0413 above: the machine id (MID_VAX) and the
		 * flags are packed into the first longword (htobe32(mid<<16|magic))
		 * and the 32-byte header maps as the head of the text segment, so
		 * the image loads at VO_AOUT_LDPGSZ (0x1000, page 0 unmapped)
		 * rather than 0.  Their ELF eras (netbsd15elf/netbsd, openbsdelf/
		 * openbsd64) take the elf_link() path instead and never reach here. */
		Midtag = (Universe == UNIV_NETBSDAOUT || Universe == UNIV_OPENBSD);

		if (Midtag)
			Tbase = VO_AOUT_LDPGSZ + VO_EXECSZ; /* header at 0x1000, text at 0x1020 */
	}

	/* One format per link.  Mixing them would need a converter in the
	 * middle, and objcopy already is one. */
	for (i = 1; i < Nobj; i++)
		if (Obj[i].e.fmt == VO_ELF32 != (Obj[0].e.fmt == VO_ELF32))
			die("cannot mix a.out and ELF inputs; convert with "
			    "vax11-objcopy first");

	if (Obj[0].e.fmt == VO_ELF32)
		return elf_link();

	/* Lay out: all text, then all data, then all bss.  Addresses are
	 * assigned before relocation because relocation needs them. */
	for (i = 0; i < Nobj; i++) {
		Obj[i].tbase = Tbase + Tsize;
		Tsize += Obj[i].e.text;
	}

	/* Where data begins in ADDRESS space.  OMAGIC packs it against the text;
	 * the other two round up to a page, and the gap is real -- a symbol in
	 * data is at the rounded address, so relocation has to use it too.  The
	 * page is the target era's: 512 for 32V/System III, 1024 for 3BSD and 4.x
	 * (Univ_round is 0x1FF for the 512-byte eras, 0x3FF or 0 otherwise).  With
	 * no universe selected it stays the plain VAX page, as it always was. */
	{
		/* ZMAGIC always rounds to the 1024-byte page, as every 4.x ld
		 * did; an NMAGIC page is 1024 only for 3BSD (Univ_round 0x3FF),
		 * else the 512-byte VAX page -- which is also the default when no
		 * era was selected.  apsim's loader rounds by the identical rule. */
		uint32_t page = Midtag ? (uint32_t)VO_AOUT_LDPGSZ
			      : (Omagic == 0413) ? 1024u
			      : (Universe >= 0 && Univ_round != 0x1FF) ? 1024u
			      : (uint32_t)VAX_NBPG;

		/* Midtag: Tbase is 0x1020, so rounding Tbase+Tsize up to 0x1000
		 * lands data at 0x1000 + roundup(header+text) -- the header-in-page
		 * layout the kernel's N_DATADDR computes, with no special case here. */
		Dstart = (Omagic == 0407) ? Tbase + Tsize
					  : (Tbase + Tsize + page - 1) & ~(page - 1u);
	}

	for (i = 0; i < Nobj; i++) {
		Obj[i].dbase = Dstart + Dsize;
		Dsize += Obj[i].e.data;
	}

	for (i = 0; i < Nobj; i++) {
		Obj[i].bbase = Dstart + Dsize + Bsize;
		Bsize += Obj[i].e.bss;
	}

	/* Now every defined symbol's final value: its object's segment base
	 * plus where it sat inside that segment. */
	for (i = 0; i < Nobj; i++) {
		long ns = vo_nsyms(&Obj[i].e), k;

		for (k = 0; k < ns; k++) {
			struct vo_sym s;
			int g, ty;

			if (!vo_sym_at(Obj[i].d, Obj[i].n, &Obj[i].e, k, &s)
			    || !s.name[0])
				continue;

			if (!(s.type & VO_N_EXT) || (s.type & VO_N_STAB))
				continue;

			ty = s.type & VO_N_TYPE;

			if (ty == VO_N_UNDF)
				continue;

			g = find_gsym(s.name);

			if (g < 0)
				continue;

			Gsym[g].value = s.value + seg_delta(&Obj[i], (uint32_t)ty);
			Gsym[g].seg = ty;	/* remember which segment, for -r */
			Gsym[g].defined = 1;
		}
	}

	/* Common blocks get storage after bss, in the order first seen.  A
	 * relocatable (-r) link must leave them common -- N_UNDF with the size
	 * in n_value -- so the final executable link places and merges them;
	 * allocating here would bake a bss address into every object. */
	if (!Rflag)
		for (j = 0; j < Ngsym; j++)
			if (!Gsym[j].defined && Gsym[j].common) {
				Gsym[j].value = Dstart + Dsize + Bsize;
				Bsize += (Gsym[j].size + 3) & ~3u;
				Gsym[j].seg = VO_N_BSS;
				Gsym[j].defined = 1;
			}

	/* The three symbols the LINKER defines rather than any object: _etext
	 * at the end of text, _edata at the end of data, _end at the end of
	 * bss.  Nothing declares them and every libc uses them -- 3BSD's sbrk
	 * begins `nd: .long _end', so the break starts at the end of the image
	 * and malloc grows from there.  Without them a program links only if it
	 * never allocates, which is why nothing here noticed until a compiler
	 * had to be linked.
	 *
	 * Defined only if referenced, so they cannot collide with a program
	 * that has its own.  They are set here, after the layout and before
	 * symbol values are resolved, because that is the one point where the
	 * segment ends are known and nothing has read a value yet.
	 *
	 * AFTER the common blocks above, not before: commons grow bss, and an
	 * _end computed first points into the middle of it.  sbrk starts the
	 * heap at _end, so malloc then hands out memory that is already some
	 * program variable -- which is how yacc came to overwrite its own
	 * toklev[] and die.
	 *
	 * Only for a FINAL link.  A relocatable (-r) output must leave these
	 * undefined for the eventual executable link: 32V's libc build runs
	 * `ld -x -r' on every member to strip locals, and sbrk.o references
	 * _end -- so defining it here bakes each object's own end-of-text in as
	 * _end, and that stale value then beats the real end-of-bss at the
	 * program link, dropping the heap on top of the image. */
	if (!Rflag) {
		static const struct { const char *nm; int seg; } linkdef[] = {
			{ "_etext", 0 }, { "_edata", 1 }, { "_end", 2 },
		};
		size_t li;

		for (li = 0; li < sizeof linkdef / sizeof *linkdef; li++) {
			int g = find_gsym(linkdef[li].nm);

			if (g < 0 || Gsym[g].defined)
				continue;

			Gsym[g].value = linkdef[li].seg == 0 ? Tbase + Tsize
					: linkdef[li].seg == 1 ? Dstart + Dsize
					: Dstart + Dsize + Bsize;
			Gsym[g].seg = linkdef[li].seg == 0 ? VO_N_TEXT
				    : linkdef[li].seg == 1 ? VO_N_DATA
							   : VO_N_BSS;
			Gsym[g].defined = 1;
		}
	}


	text = calloc(1, (size_t)(Tsize ? Tsize : 1));
	data = calloc(1, (size_t)(Dsize ? Dsize : 1));

	if (!text || !data)
		die("out of memory");

	for (i = 0; i < Nobj; i++) {
		struct obj *o = &Obj[i];
		long rbase = o->e.txtoff + (long)o->e.text + (long)o->e.data;

		memcpy(text + toff, o->d + o->e.txtoff, (size_t)o->e.text);
		memcpy(data + doff, o->d + o->e.txtoff + o->e.text,
		       (size_t)o->e.data);
		relocate(o, text + toff, (long)o->e.text, rbase, o->e.trsize,
			 o->tbase);
		relocate(o, data + doff, (long)o->e.data,
			 rbase + (long)o->e.trsize, o->e.drsize, o->dbase);
		toff += o->e.text;
		doff += o->e.data;
	}

	if (Entrysym) {
		int g = find_gsym(Entrysym);

		if (g < 0 || !Gsym[g].defined)
			die("-e %s: undefined", Entrysym);

		entry = Gsym[g].value;
	}
	else
		entry = Tbase;

	if (Errors)
		die("%d error%s", Errors, Errors == 1 ? "" : "s");

	if (Rflag)
		Sflag = 0; /* a relocatable output without symbols is unusable */

	/* -r: copy every relocation record out, with r_address moved to where
	 * the field now sits and r_symbolnum renumbered into the OUTPUT symbol
	 * table.  The renumbering is the part that has to be right: an index
	 * left pointing into the input object's table names some unrelated
	 * symbol in the result, which relinks without complaint. */
	unsigned char *orel = NULL;
	long ntrel = 0, ndrel = 0;

	if (Rflag) {
		long cap = 0, k;

		for (i = 0; i < Nobj; i++)
			cap += (long)Obj[i].e.trsize + (long)Obj[i].e.drsize;

		orel = malloc((size_t)(cap ? cap : 1));

		if (!orel)
			die("out of memory");

		for (k = 0; k < 2; k++)
			for (i = 0; i < Nobj; i++) {
				struct obj *o = &Obj[i];
				long rb = o->e.txtoff + (long)o->e.text
					  + (long)o->e.data
					  + (k ? (long)o->e.trsize : 0);
				uint32_t rs = k ? o->e.drsize : o->e.trsize;
				uint32_t base = k ? o->dbase - Dstart : o->tbase;
				uint32_t j;

				for (j = 0; j + VO_RELSZ <= rs; j += VO_RELSZ) {
					struct vo_reloc r;
					unsigned char *q;
					uint32_t w;

					vo_reloc_at(o->d, rb + j, &r);
					q = orel + ntrel + ndrel;
					ple32(q, r.address + base);
					w = (r.pcrel ? 1u << 24 : 0)
					    | ((uint32_t)r.length << 25)
					    | (r.extern_ ? 1u << 27 : 0);

					if (r.extern_) {
						struct vo_sym sy;
						int g = -1;

						if (vo_sym_at(o->d, o->n, &o->e,
							      (long)r.symbolnum,
							      &sy)
						    && sy.name[0])
							g = find_gsym(sy.name);

						if (g < 0) {
							fprintf(stderr, "%s: %s: "
								"relocation names "
								"an unknown "
								"symbol\n", Prog,
								o->name);
							Errors++;
							continue;
						}

						w |= (uint32_t)g & 0xffffff;
					}
					else
						w |= r.symbolnum & 0xffffff;

					ple32(q + 4, w);

					if (k)
						ndrel += VO_RELSZ;
					else
						ntrel += VO_RELSZ;
				}
			}
	}

	{
		unsigned char h[VO_EXECSZ];
		unsigned char *syms = NULL;
		char *strs = NULL;
		int stride = Sys3syms ? VO_NL_SYS3 : VO_NL_BSD;
		long symn = 0, strn = Sys3syms ? 0 : 4;

		if (!Sflag) {
			int k;

			syms = malloc((size_t)Ngsym * stride + 1);
			strs = Sys3syms ? NULL : malloc(64 + (size_t)Ngsym * 260);

			if (!syms || (!Sys3syms && !strs))
				die("out of memory");

			for (k = 0; k < Ngsym; k++) {
				unsigned char ty;
				uint32_t val;

				/* Under -r EVERY global goes out, defined or
				 * not, and in gsym order -- because that order
				 * is exactly what the renumbered relocation
				 * indices refer to.  Skipping the undefined
				 * ones would shift every index after them. */
				if (!Rflag && !Gsym[k].defined)
					continue;

				/* Emit the symbol's REAL segment, not always
				 * TEXT.  A data or bss global written as N_TEXT
				 * relinks to a text address -- which is how a
				 * relocatable libc's _iob ended up pointing into
				 * the text segment, so stdout's buffer pointer
				 * was garbage.  A common stays N_UNDF with its
				 * size in n_value, for the final link to place. */
				if (Gsym[k].defined) {
					ty = (unsigned char)(Gsym[k].seg | VO_N_EXT);
					val = Gsym[k].value;
				} else if (Gsym[k].common) {
					ty = VO_N_EXT;		/* N_UNDF|N_EXT */
					val = Gsym[k].size;
				} else {
					ty = VO_N_EXT;
					val = 0;
				}

				if (Sys3syms) {
					/* Pre-flexnames nlist: 8 bytes of name IN
					 * the entry, NUL-padded and truncated to 8
					 * as the era's own ld did, then no string
					 * table at all. */
					size_t nl = strlen(Gsym[k].name);

					memset(syms + symn, 0, VO_S3_NAMSZ);
					memcpy(syms + symn, Gsym[k].name,
					       nl < VO_S3_NAMSZ ? nl : VO_S3_NAMSZ);
					syms[symn + 8] = ty;
					syms[symn + 9] = 0;
					syms[symn + 10] = syms[symn + 11] = 0; /* n_desc */
					ple32(syms + symn + 12, val);
				} else {
					size_t l = strlen(Gsym[k].name) + 1;

					ple32(syms + symn, (uint32_t)strn);
					syms[symn + 4] = ty;
					syms[symn + 5] = 0;
					syms[symn + 6] = syms[symn + 7] = 0;
					ple32(syms + symn + 8, val);
					memcpy(strs + strn, Gsym[k].name, l);
					strn += (long)l;
				}
				symn += stride;
			}

			if (!Sys3syms)
				ple32((unsigned char *)strs, (uint32_t)strn);
		}
		else
			strn = 0;

		memset(h, 0, sizeof h);
		/* ZMAGIC rounds the text segment up to the 1024-byte page, so the
		 * data that follows starts on a page boundary in the FILE -- which
		 * is what a demand-paging kernel maps, as every 4.x ld arranged.
		 * The data VA (Dstart) is already that same rounded value, so this
		 * only pads the text in the file and records the padded a_text;
		 * NMAGIC/OMAGIC keep the actual size. */
		/* Midtag counts the 32-byte header into the text segment and rounds
		 * to the 4K VAX a.out page; classic ZMAGIC rounds the text alone to
		 * 1024; NMAGIC/OMAGIC keep the actual size. */
		uint32_t a_text = Midtag
			? ((VO_EXECSZ + Tsize + (VO_AOUT_LDPGSZ - 1u)) & ~(uint32_t)(VO_AOUT_LDPGSZ - 1u))
			: (Omagic == 0413) ? ((Tsize + 1023u) & ~1023u) : Tsize;

		/* The first longword is either a plain magic (little-endian) or, for
		 * NetBSD/OpenBSD, htobe32(MID_VAX<<16 | magic) -- a big-endian word
		 * whose high bytes carry the machine id, which is what dates the file
		 * as one of theirs. */
		if (Midtag) {
			uint32_t mm = ((uint32_t)VO_MID_VAX << 16) | Omagic;

			h[0] = (unsigned char)(mm >> 24);
			h[1] = (unsigned char)(mm >> 16);
			h[2] = (unsigned char)(mm >> 8);
			h[3] = (unsigned char)mm;
		} else
			ple32(h, Omagic);

		ple32(h + 4, a_text);
		ple32(h + 8, Dsize);
		ple32(h + 12, Bsize);
		ple32(h + 16, (uint32_t)symn);
		ple32(h + 20, entry);
		ple32(h + 24, (uint32_t)ntrel);
		ple32(h + 28, (uint32_t)ndrel);

		out = fopen(Outname, "wb");

		if (!out)
			die("%s: %s", Outname, strerror(errno));

		fwrite(h, 1, sizeof h, out);

		/* Classic ZMAGIC puts the text at file offset 1024 so a page of
		 * the file maps to a page of memory; the header sits in the hole
		 * ahead of it.  Midtag instead maps the header itself (text follows
		 * it directly at file offset 32), so there is no hole. */
		if (Omagic == 0413 && !Midtag) {
			long pad = 1024 - (long)sizeof h;

			while (pad-- > 0)
				fputc(0, out);
		}

		fwrite(text, 1, (size_t)Tsize, out);
		{
			/* Pad the text segment to a_text.  Midtag's a_text counts the
			 * header, so its pad is a_text - header - text. */
			long tp = (long)a_text - (Midtag ? (long)VO_EXECSZ : 0) - (long)Tsize;

			while (tp-- > 0)
				fputc(0, out);
		}
		fwrite(data, 1, (size_t)Dsize, out);

		if (ntrel + ndrel)
			fwrite(orel, 1, (size_t)(ntrel + ndrel), out);

		if (symn)
			fwrite(syms, 1, (size_t)symn, out);

		if (strn)
			fwrite(strs, 1, (size_t)strn, out);

		fclose(out);
		chmod(Outname, 0755);
	}

	return 0;
}
