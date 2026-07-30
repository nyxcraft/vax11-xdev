/*
 * vax11-ranlib -- build an archive's symbol directory, in whichever form the
 * archive is already written in.
 *
 * usage: vax11-ranlib [-v] archive ...
 *        vax11-ranlib -t archive ...     touch: report what would be indexed
 *
 * The point of a symbol directory is that ld can find which member defines a
 * symbol without reading every member.  Every family invented its own, and the
 * differences are not cosmetic:
 *
 *   BSD    a member named "__.SYMDEF", first in the archive.  A longword count
 *          of BYTES (not entries), pairs of {string offset, member offset},
 *          then a longword string-table size and the strings.  VAX byte order,
 *          because a BSD archive was never meant to leave the machine.
 *   SysV   a member named "/", first.  A big-endian count of ENTRIES, then that
 *          many big-endian member offsets, then the names run together.  The
 *          names are in the same order as the offsets, which is the only thing
 *          tying them together -- there is no index in the entry itself.
 *   SysV1  the "<ar>" archive header reserves a size field for the directory,
 *          which sits immediately after it: {name[8], offset[4]} per symbol,
 *          big-endian, names blank-padded rather than NUL-terminated.
 *
 * Two of those count bytes and one counts entries; two are native-endian and
 * two are big-endian; one puts the count in the member and one in the archive
 * header.  Getting a symbol directory "nearly" right produces a link that
 * silently misses definitions, so each is written from its own description
 * rather than from a shared approximation.
 */
#include <sys/stat.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The date stamped on the symbol directory.  ranlib has always written the
 * current time here, and that is still what happens by default; the variable
 * is honoured because otherwise two runs over the same input produce
 * different files whenever they straddle a second boundary.  That is a real
 * and intermittent difference, not a theoretical one -- it is what made the
 * idempotency test fail about one run in three.
 *
 * SOURCE_DATE_EPOCH is the usual reproducible-builds convention, so a build
 * that already sets it gets byte-identical archives without asking. */
static time_t
dir_date(void)
{
	const char *e = getenv("SOURCE_DATE_EPOCH");
	char *end;
	long v;

	if (!e || !*e)
		return time(NULL);

	v = strtol(e, &end, 10);

	if (*end || v < 0)
		return time(NULL);

	return (time_t)v;
}


#include "a.out.h"
#include "vaxar.h"
#include "vaxobj.h"

static const char *Prog = "vax11-ranlib";
static int Verbose, Touch;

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

static uint32_t
le32(const unsigned char *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16)
	       | ((uint32_t)p[3] << 24);
}

static void
ple32(unsigned char *p, uint32_t v)
{
	p[0] = (unsigned char)v;
	p[1] = (unsigned char)(v >> 8);
	p[2] = (unsigned char)(v >> 16);
	p[3] = (unsigned char)(v >> 24);
}

static uint32_t
be32(const unsigned char *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
	       | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void
pbe32(unsigned char *p, uint32_t v)
{
	p[0] = (unsigned char)(v >> 24);
	p[1] = (unsigned char)(v >> 16);
	p[2] = (unsigned char)(v >> 8);
	p[3] = (unsigned char)v;
}

/* ------------------------------------------------------- the collected index */

struct sym {
	char *name;
	long  memoff; /* offset of the defining member's HEADER */
};

static struct sym *Syms;
static long	   Nsym, Maxsym;

static void
addsym(const char *name, long memoff)
{
	if (Nsym == Maxsym) {
		Maxsym = Maxsym ? Maxsym * 2 : 256;
		Syms = realloc(Syms, (size_t)Maxsym * sizeof *Syms);

		if (!Syms)
			die("out of memory");
	}

	Syms[Nsym].name = strdup(name);
	Syms[Nsym].memoff = memoff;

	if (!Syms[Nsym].name)
		die("out of memory");

	Nsym++;
}

/* Pull the exported symbols out of one a.out member.  A symbol counts if it is
 * external AND actually defined here -- an external undefined entry is a
 * REFERENCE, and indexing those would make ld pull in a member that cannot
 * satisfy anything.  The exception is a common block (N_UNDF|N_EXT with a
 * non-zero value), which does define storage and has to be found. */
static int
scan_member(const unsigned char *d, long dataoff, long size, long memoff)
{
	const unsigned char *b = d + dataoff;
	struct vo_exec e;
	long i, n, found = 0;

	/* Read the symbol table through the shared vo_* reader rather than
	 * open-coding one.  The two a.out flavours differ exactly here: 4.x
	 * indexes a string table from a 12-byte nlist, while the pre-4.0
	 * layout that 32V and System III use carries eight bytes of name
	 * inline in a 16-byte entry and has no string table at all.  Parsing
	 * only the 4.x form silently indexed NOTHING for a 32V or System III
	 * member -- and an index that is well formed but empty is worse than
	 * no index, because ld believes it and never falls back to scanning.
	 * The symptom was a library whose members exist, whose symbols nm
	 * lists, and which resolves nothing.
	 */
	if (!vo_detect(b, size, &e) || e.fmt == VO_ELF32 || !e.syms)
		return 0; /* not a VAX a.out, or stripped: nothing to index */

	n = vo_nsyms(&e);

	for (i = 0; i < n; i++) {
		struct vo_sym sy;

		if (!vo_sym_at(b, size, &e, i, &sy) || !sy.name[0])
			continue;

		if (!(sy.type & VO_N_EXT) || (sy.type & VO_N_STAB))
			continue;

		/* A common block (N_UNDF|N_EXT with a non-zero value) does
		 * define storage and has to be found; a plain undefined is a
		 * reference and indexing it would make ld pull a member that
		 * cannot satisfy anything. */
		if ((sy.type & VO_N_TYPE) == VO_N_UNDF && !sy.value)
			continue;

		addsym(sy.name, memoff);
		found++;
	}

	return (int)found;
}

/* --------------------------------------------------------------- directories */

/* BSD: longword byte-count, {strx, memoff} pairs, longword string size, strings.
 * All in the VAX's own byte order. */
static unsigned char *
build_bsd(long *lenp, long dirsize_guess)
{
	long i, strsz = 0, pos, tabsz = Nsym * 8;
	unsigned char *b;

	for (i = 0; i < Nsym; i++)
		strsz += (long)strlen(Syms[i].name) + 1;

	*lenp = 4 + tabsz + 4 + strsz;
	b = calloc(1, (size_t)*lenp);

	if (!b)
		die("out of memory");

	ple32(b, (uint32_t)tabsz); /* BYTES of ranlib entries, not a count */
	pos = 4 + tabsz;
	ple32(b + pos, (uint32_t)strsz);
	pos += 4;

	{
		/* The SYMDEF string table is self-contained: its size word precedes
		 * it and byte 0 is a real name byte -- the first symbol's, with
		 * ran_strx = 0.  (This is NOT an a.out string table, whose byte 0 is
		 * a reserved length; getting the two confused shifts every ran_strx
		 * by one and grows the table a byte, harmless to ld but not the bytes
		 * 4.2..4.4BSD ranlib wrote.) */
		long sp = 0;

		for (i = 0; i < Nsym; i++) {
			size_t l = strlen(Syms[i].name) + 1;

			ple32(b + 4 + i * 8, (uint32_t)sp);
			ple32(b + 4 + i * 8 + 4,
			      (uint32_t)(Syms[i].memoff + dirsize_guess));
			memcpy(b + pos + sp, Syms[i].name, l);
			sp += (long)l;
		}
	}

	return b;
}

/* System V: big-endian ENTRY count, that many big-endian offsets, then the
 * names run together in the same order. */
static unsigned char *
build_sysv(long *lenp, long dirsize_guess)
{
	long i, strsz = 0, pos;
	unsigned char *b;

	for (i = 0; i < Nsym; i++)
		strsz += (long)strlen(Syms[i].name) + 1;

	*lenp = 4 + Nsym * 4 + strsz;
	b = calloc(1, (size_t)*lenp);

	if (!b)
		die("out of memory");

	pbe32(b, (uint32_t)Nsym);
	pos = 4 + Nsym * 4;

	for (i = 0; i < Nsym; i++) {
		size_t l = strlen(Syms[i].name) + 1;

		pbe32(b + 4 + i * 4, (uint32_t)(Syms[i].memoff + dirsize_guess));
		memcpy(b + pos, Syms[i].name, l);
		pos += (long)l;
	}

	return b;
}

/* System V R1: {name[8] blank-padded, offset[4] big-endian} per symbol, sitting
 * immediately after the archive header, whose ar_syms field gives the entry
 * count (5.0 ar.h: "number of ar_sym entries"), each entry a fixed 12 bytes. */
static unsigned char *
build_sysv1(long *lenp)
{
	long i;
	unsigned char *b;

	*lenp = Nsym * AR_S1_SYMSZ;
	b = calloc(1, (size_t)(*lenp ? *lenp : 1));

	if (!b)
		die("out of memory");

	for (i = 0; i < Nsym; i++) {
		size_t l = strlen(Syms[i].name);

		memset(b + i * AR_S1_SYMSZ, ' ', 8);
		memcpy(b + i * AR_S1_SYMSZ, Syms[i].name, l > 8 ? 8 : l);
		pbe32(b + i * AR_S1_SYMSZ + 8, (uint32_t)Syms[i].memoff);
	}

	return b;
}

/* ------------------------------------------------------------- the rewrite
 *
 * The directory has to name each member by its offset in the FINISHED archive,
 * and inserting the directory is what moves them -- so the offsets depend on a
 * size that depends on the offsets.  It only looks circular: every field is
 * fixed width, so the directory's LENGTH depends on the symbol names alone.
 * Measure first, then place, then fill in.  An existing directory is dropped on
 * the way through, which is what makes running ranlib twice a no-op instead of
 * an accumulation.
 */
static long
dir_len(enum ar_fmt fmt)
{
	long i, strsz = 0;

	if (fmt == AR_SYSV1)
		return Nsym * AR_S1_SYMSZ;

	for (i = 0; i < Nsym; i++)
		strsz += (long)strlen(Syms[i].name) + 1;

	if (fmt == AR_SYSV)
		return 4 + Nsym * 4 + strsz;

	return 4 + Nsym * 8 + 4 + strsz; /* BSD: no reserved byte 0 (see build_bsd) */
}

static enum ar_fmt
detect_buf(const unsigned char *d, long n)
{
	if (n >= AR_SMAGIC && !memcmp(d, AR_MAGIC, AR_SMAGIC)) {
		long p = AR_SMAGIC;
		int guard = 0;

		while (guard++ < 4096 && p + AR_HDRSZ <= n
		       && !memcmp(d + p + ARH_FMAG, AR_FMAG, 2)) {
			char sz[11];
			int i;

			if (!memcmp(d + p + ARH_NAME, "//", 2))
				return AR_SYSV;

			if (!memcmp(d + p + ARH_NAME, AR_EFMT1, 3))
				return AR_BSDEXT;

			for (i = 0; i < AR_NAMELEN && d[p + ARH_NAME + i] != ' '; i++)
				;

			if (i > 0 && d[p + ARH_NAME + i - 1] == '/')
				return AR_SYSV;

			memcpy(sz, d + p + ARH_SIZE, 10);
			sz[10] = 0;
			p += AR_HDRSZ + AR_PAD(strtol(sz, NULL, 10));
		}

		return AR_PORTABLE;
	}

	if (n >= AR_SYSV1MAGZ && !memcmp(d, AR_SYSV1MAG, AR_SYSV1MAGZ))
		return AR_SYSV1;

	if (n >= 4 && le32(d) == AR_OLD_MAGIC)
		return AR_OLD;

	return AR_UNKNOWN;
}

/* Is this member the archive's own bookkeeping rather than an object? */
static int
is_housekeeping(const char *name)
{
	return !strcmp(name, AR_BSD_SYM) || !strcmp(name, "__.SYMDEF SORTED")
	       || !strcmp(name, AR_SYSV_SYM) || !strcmp(name, AR_SYSV_STR)
	       || !strcmp(name, "/") || !strcmp(name, "//");
}

/* One member header, decoded far enough to walk and to know what it is. */
struct walkent {
	char name[64];
	long hdr;  /* header size */
	long size; /* data size */
};

static int
next_member(const unsigned char *d, long n, long p, enum ar_fmt fmt,
	    struct walkent *w)
{
	if (fmt == AR_OLD) {
		if (p + AR_OLD_HDRSZ > n)
			return 0;

		memcpy(w->name, d + p, AR_OLD_NAMELEN);
		w->name[AR_OLD_NAMELEN] = 0;
		w->size = (long)le32(d + p + 28);
		w->hdr = AR_OLD_HDRSZ;
	}
	else if (fmt == AR_SYSV1) {
		if (p + AR_S1_MEMSZ > n || !d[p])
			return 0;

		memcpy(w->name, d + p, AR_S1_NAMLEN);
		w->name[AR_S1_NAMLEN] = 0;
		w->size = (long)be32(d + p + 32);
		w->hdr = AR_S1_MEMSZ;
	}
	else {
		char szb[11];
		int k;

		if (p + AR_HDRSZ > n || memcmp(d + p + ARH_FMAG, AR_FMAG, 2))
			return 0;

		memcpy(w->name, d + p + ARH_NAME, AR_NAMELEN);
		w->name[AR_NAMELEN] = 0;

		for (k = AR_NAMELEN - 1; k >= 0 && w->name[k] == ' '; k--)
			w->name[k] = 0;

		k = (int)strlen(w->name);

		if (k > 1 && w->name[k - 1] == '/')
			w->name[k - 1] = 0;

		memcpy(szb, d + p + ARH_SIZE, 10);
		szb[10] = 0;
		w->size = strtol(szb, NULL, 10);
		w->hdr = AR_HDRSZ;
	}

	if (w->size < 0 || p + w->hdr + w->size > n)
		return 0;

	return 1;
}

static void
do_archive(const char *path)
{
	unsigned char *d, *dir;
	long n, first, p, dirlen, dirmem, base, i;
	long strtab_off = -1, strtab_len = 0; /* the SysV "//" long-name table */
	enum ar_fmt fmt;
	struct stat sb;
	struct walkent w;
	FILE *f, *out;
	char tmp[1200];
	int objs = 0;

	if (stat(path, &sb) != 0 || !(f = fopen(path, "rb")))
		die("%s: %s", path, strerror(errno));

	n = (long)sb.st_size;
	d = malloc((size_t)(n ? n : 1));

	if (!d || fread(d, 1, (size_t)n, f) != (size_t)n)
		die("%s: read failed", path);

	fclose(f);
	fmt = detect_buf(d, n);

	if (fmt == AR_UNKNOWN)
		die("%s: not an archive", path);

	/* sysv1 keeps its directory headerless, right after the archive header;
	 * ar_syms is a COUNT of {name[8],ptr[4]} entries (AT&T's own 5.0 ar.h:
	 * "number of ar_sym entries"), so the first member is that many 12-byte
	 * entries past the header. */
	first = (fmt == AR_OLD)	    ? 4
		: (fmt == AR_SYSV1) ? AR_S1_HDRSZ + (long)be32(d + 24) * AR_S1_SYMSZ
				    : AR_SMAGIC;

	for (i = 0; i < Nsym; i++)
		free(Syms[i].name);

	Nsym = 0;

	/* Skip a directory that is already there, so this is idempotent rather
	 * than cumulative.  Only at the front: a "__.SYMDEF" in the middle is
	 * somebody's object file, not our bookkeeping. */
	p = first;

	while (p < n && next_member(d, n, p, fmt, &w) && is_housekeeping(w.name)) {
		/* The "//" long-name table is housekeeping too, but unlike the
		 * symbol directory it must be PRESERVED -- the members' "/<off>"
		 * names point into it.  next_member normalises both "/" and "//"
		 * to "/", so the two slashes are read from the raw name field. */
		if (fmt == AR_SYSV
		    && d[p + ARH_NAME] == '/' && d[p + ARH_NAME + 1] == '/') {
			strtab_off = p;
			strtab_len = w.hdr + AR_PAD(w.size);
		}

		p += w.hdr + AR_PAD(w.size);
	}

	first = p;

	/* Pass one: symbols, with offsets relative to the first kept member. */
	while (p < n && next_member(d, n, p, fmt, &w)) {
		if (!is_housekeeping(w.name)
		    && scan_member(d, p + w.hdr, w.size, p - first) > 0)
			objs++;

		p += w.hdr + AR_PAD(w.size);
	}

	if (Touch) {
		printf("%s: %s, %ld symbol%s from %d object%s\n", path,
		       ar_fmt_name(fmt), Nsym, Nsym == 1 ? "" : "s", objs,
		       objs == 1 ? "" : "s");
		free(d);
		return;
	}

	/* Pass two: place it.  The length depends only on the names, so it can
	 * be measured before the offsets it contains are known. */
	dirlen = dir_len(fmt);
	dirmem = (fmt == AR_SYSV1) ? dirlen : AR_HDRSZ + AR_PAD(dirlen);
	base = ((fmt == AR_OLD) ? 4 : (fmt == AR_SYSV1) ? AR_S1_HDRSZ : AR_SMAGIC)
	       + dirmem + strtab_len; /* members sit after the armap AND the "//" */

	if (fmt == AR_SYSV1) /* offsets are absolute; the directory precedes them */
		for (i = 0; i < Nsym; i++)
			Syms[i].memoff += base;

	dir = (fmt == AR_SYSV1)	 ? build_sysv1(&dirlen)
	      : (fmt == AR_SYSV) ? build_sysv(&dirlen, base)
				 : build_bsd(&dirlen, base);

	snprintf(tmp, sizeof tmp, "%s.ranlib.tmp", path);
	out = fopen(tmp, "wb");

	if (!out)
		die("%s: %s", tmp, strerror(errno));

	/* Note on the AR_OLD case: 32V, 3BSD, and System III shipped NO ranlib,
	 * and their `ld' parses EVERY member as an object -- it would hit the
	 * __.SYMDEF written here, fail its magic-number check, and abort the link.
	 * So an old-format index is meaningful only to a 4.x-or-later `ld' that
	 * knows to skip __.SYMDEF (as pre-4.0 archives kept under 4BSD's usr/old
	 * were), never to a genuine 32V/3BSD/System III one.  We still build it --
	 * it is what makes the reader's inline-name symbol path testable and it is
	 * a real historical artifact -- but that is the caveat. */
	if (fmt == AR_OLD) {
		unsigned char mg[4];

		ple32(mg, AR_OLD_MAGIC);
		fwrite(mg, 1, 4, out);
	}
	else if (fmt == AR_SYSV1) {
		unsigned char h[AR_S1_HDRSZ];

		memcpy(h, d, AR_S1_HDRSZ); /* keep the name and date fields */
		pbe32(h + 24, (uint32_t)Nsym); /* ar_syms: the ENTRY COUNT, not bytes */
		fwrite(h, 1, sizeof h, out);
	}
	else
		fwrite(AR_MAGIC, 1, AR_SMAGIC, out);

	/* The directory itself.  SysV1 has no header for it -- the archive
	 * header's size field is what delimits it. */
	if (fmt == AR_OLD) {
		unsigned char h[AR_OLD_HDRSZ];

		memset(h, 0, sizeof h);
		strncpy((char *)h, AR_BSD_SYM, AR_OLD_NAMELEN);
		ple32(h + 16, (uint32_t)dir_date());
		ple32(h + 24, 0100644);
		ple32(h + 28, (uint32_t)dirlen);
		fwrite(h, 1, sizeof h, out);
	}
	else if (fmt != AR_SYSV1) {
		char h[AR_HDRSZ], t[32];
		int k;

		memset(h, ' ', AR_HDRSZ);
		memcpy(h + ARH_NAME, fmt == AR_SYSV ? AR_SYSV_SYM : AR_BSD_SYM,
		       strlen(fmt == AR_SYSV ? AR_SYSV_SYM : AR_BSD_SYM));
		k = snprintf(t, sizeof t, "%ld", (long)dir_date());
		memcpy(h + ARH_DATE, t, (size_t)k);
		memcpy(h + ARH_UID, "0", 1);
		memcpy(h + ARH_GID, "0", 1);
		/* The toc member's mode, matching what each lineage's own tool
		 * stamped: 4.x ranlib wrote the full 0100644 for __.SYMDEF, SysV
		 * ar wrote a bare 0 for the "/" armap. */
		{
			const char *md = (fmt == AR_SYSV) ? "0" : "100644";

			memcpy(h + ARH_MODE, md, strlen(md));
		}
		k = snprintf(t, sizeof t, "%ld", dirlen);
		memcpy(h + ARH_SIZE, t, (size_t)k);
		memcpy(h + ARH_FMAG, AR_FMAG, 2);
		fwrite(h, 1, AR_HDRSZ, out);
	}

	fwrite(dir, 1, (size_t)dirlen, out);

	if (fmt != AR_SYSV1 && (dirlen & 1))
		fputc('\n', out);

	if (strtab_len) /* re-emit the "//" table between the armap and the members */
		fwrite(d + strtab_off, 1, (size_t)strtab_len, out);

	fwrite(d + first, 1, (size_t)(n - first), out);
	fclose(out);

	if (rename(tmp, path) != 0)
		die("%s: %s", path, strerror(errno));

	if (Verbose)
		printf("%s: %s, %ld symbols from %d objects\n", path,
		       ar_fmt_name(fmt), Nsym, objs);

	free(dir);
	free(d);
}

int
main(int argc, char **argv)
{
	int i;

	for (i = 1; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
		if (!strcmp(argv[i], "-v"))
			Verbose = 1;
		else if (!strcmp(argv[i], "-t"))
			Touch = 1;
		else {
			fprintf(stderr, "usage: %s [-v] [-t] archive ...\n", Prog);
			return 2;
		}
	}

	if (i >= argc) {
		fprintf(stderr, "usage: %s [-v] [-t] archive ...\n", Prog);
		return 2;
	}

	for (; i < argc; i++)
		do_archive(argv[i]);

	return 0;
}
