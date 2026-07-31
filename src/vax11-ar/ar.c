/*
 * vax11-ar -- read and write the archive formats a VAX UNIX toolchain meets.
 *
 * usage: vax11-ar t|p|x|r [v] archive [member ...]
 *        vax11-ar -i archive          identify the format and stop
 *
 * The format is DETECTED, not declared: every one of them is identifiable from
 * its first bytes, so there is no reason to make the caller say.  -f overrides
 * it for writing, where there is a genuine choice to make.
 *
 * Reading came first because ranlib and ld need it first.  Writing supports
 * the two formats a VAX toolchain would actually produce -- the old one and
 * the portable one -- and refuses the rest rather than emitting something
 * close but not right.
 */
#include <sys/stat.h>
#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>
#include <sys/wait.h>

#include "vaxar.h"

static const char *Prog = "vax11-ar";
static const char *ArgV0 = "vax11-ar"; /* to find vax11-ranlib beside us */
static int Verbose;
static int Preserve; /* -o: restore each extracted file's modification time */
static int Trunc;    /* -T: truncate a long name to 15 chars instead of "#1/"
		      * (the BSD Net/2..4.4 meaning; GNU's thin-archive -T is a
		      * different feature and is not emulated) */
static int Update;   /* -u: for r, replace a member only if the file is newer */
static int Mksym;    /* -s: (re)build the symbol table -- done by vax11-ranlib,
		      * the way BSD's ranlib and ar have always split the work */

static void run_ranlib(const char *arch); /* defined below */

/* Whether a modifying op should refresh the symbol index afterward: always for
 * the SysV forms, whose consumers (GNU ld, and SVR2's ar which rebuilt on every
 * change) expect the "/" index maintained; and on explicit -s for the BSD forms,
 * where ranlib was always a separate, opt-in step. */
static int
want_index(enum ar_fmt fmt)
{
	return Mksym || fmt == AR_SYSV || fmt == AR_SYSV1;
}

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

/* little-endian fetches: the VAX wrote these, and the host may not be one */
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

/* System V's 4-byte fields go through AT&T's sgetl()/sputl(), which are
 * machine-independent and therefore big-endian.  The old VAX format's are
 * native.  Mixing them up produces numbers that look almost right on small
 * values and wildly wrong on large ones, which is the worst way to be wrong. */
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

/* ---------------------------------------------------------------- detection
 *
 * Order matters.  AR_SYSV and AR_BSDEXT share the portable magic and are told
 * apart by what the members look like, so the magic only narrows it to
 * "portable family"; the refinement happens after the first header is read.
 */
static enum ar_fmt
detect(FILE *f)
{
	unsigned char b[AR_SMAGIC];
	size_t n = fread(b, 1, sizeof b, f);

	rewind(f);

	if (n >= AR_SMAGIC && !memcmp(b, AR_MAGIC, AR_SMAGIC))
		return AR_PORTABLE; /* refined by ar_first() below */

	if (n >= AR_SYSV1MAGZ && !memcmp(b, AR_SYSV1MAG, AR_SYSV1MAGZ))
		return AR_SYSV1;

	/* The old magic is an int on the VAX and a 16-bit word on the PDP-11.
	 * Both are accepted for identification -- being able to say "this is a
	 * PDP-11 archive, not for this tool" beats reporting it as garbage. */
	if (n >= 4 && le32(b) == AR_OLD_MAGIC)
		return AR_OLD;

	if (n >= 2) {
		unsigned m = (unsigned)b[0] | ((unsigned)b[1] << 8);

		/* A 2-byte old magic: 0177545 is a PDP-11 archive, 0177555 the
		 * older 6th-Edition one -- both recognised so ar_first() can
		 * decline them by name rather than call them garbage. */
		if (m == AR_OLD_MAGIC || m == AR_OLD_MAGIC_V6)
			return AR_OLD;
	}

	return AR_UNKNOWN;
}

/* Is the old-format archive the 32-byte VAX one or the 26-byte PDP-11 one?
 * The magic width says so directly: 4 bytes on the VAX, 2 on the PDP-11. */
static int
old_is_vax(FILE *f)
{
	unsigned char b[4];
	int r;

	rewind(f);
	r = fread(b, 1, 4, f) == 4 && le32(b) == AR_OLD_MAGIC;
	rewind(f);
	return r;
}

/* ------------------------------------------------------------------ reading */

static long
ascii_field(const char *h, int off, int len, int base)
{
	char t[16];

	if (len > (int)sizeof t - 1)
		len = (int)sizeof t - 1;

	memcpy(t, h + off, (size_t)len);
	t[len] = 0;
	return strtol(t, NULL, base);
}

/* Read the header at `pos'.  Returns 1 on success, 0 at end of archive.  For
 * the portable family this also resolves the two long-name conventions, which
 * is the whole reason the caller gets a normalised struct. */
static int
read_member(FILE *f, enum ar_fmt fmt, long pos, struct ar_member *m,
	    const char *strtab, long strtablen)
{
	char h[AR_HDRSZ];
	unsigned char ob[AR_OLD_HDRSZ];
	int i;

	memset(m, 0, sizeof *m);

	if (fseek(f, pos, SEEK_SET) != 0)
		return 0;

	if (fmt == AR_SYSV1) {
		unsigned char mb[AR_S1_MEMSZ];

		if (fread(mb, 1, AR_S1_MEMSZ, f) != AR_S1_MEMSZ)
			return 0;

		if (!mb[0])
			return 0; /* NUL name: past the last member */

		memcpy(m->name, mb, AR_S1_NAMLEN);
		m->name[AR_S1_NAMLEN] = 0;
		m->date = (long)be32(mb + 16);
		m->uid = (int)be32(mb + 20);
		m->gid = (int)be32(mb + 24);
		m->mode = (int)be32(mb + 28);
		m->size = (long)be32(mb + 32);
		m->offset = pos + AR_S1_MEMSZ;
		m->next = m->offset + AR_PAD(m->size);
		return 1;
	}

	if (fmt == AR_OLD) {
		if (fread(ob, 1, AR_OLD_HDRSZ, f) != AR_OLD_HDRSZ)
			return 0;

		memcpy(m->name, ob, AR_OLD_NAMELEN);
		m->name[AR_OLD_NAMELEN] = 0;
		m->date = (long)le32(ob + 16);
		m->uid = ob[20];
		m->gid = ob[21];
		m->mode = (int)le32(ob + 24);
		m->size = (long)le32(ob + 28);
		m->offset = pos + AR_OLD_HDRSZ;
		m->next = m->offset + AR_PAD(m->size);

		if (!strcmp(m->name, AR_BSD_SYM))
			m->is_symtab = 1; /* ranlib writes one here too */

		return 1;
	}

	if (fread(h, 1, AR_HDRSZ, f) != AR_HDRSZ)
		return 0;

	if (memcmp(h + ARH_FMAG, AR_FMAG, 2))
		return 0; /* not a header; treat as end rather than guess */

	m->date = ascii_field(h, ARH_DATE, 12, 10);
	m->uid = (int)ascii_field(h, ARH_UID, 6, 10);
	m->gid = (int)ascii_field(h, ARH_GID, 6, 10);
	m->mode = (int)ascii_field(h, ARH_MODE, 8, 8);
	m->size = ascii_field(h, ARH_SIZE, 10, 10);
	m->offset = pos + AR_HDRSZ;

	memcpy(m->name, h + ARH_NAME, AR_NAMELEN);
	m->name[AR_NAMELEN] = 0;

	/* 4.4BSD: "#1/<len>" means the real name is the first <len> bytes of
	 * the data, and ar_size COUNTS those bytes -- so the member's own
	 * content starts after them and is that much shorter. */
	if (!strncmp(m->name, AR_EFMT1, 3)) {
		long nl = strtol(m->name + 3, NULL, 10);

		if (nl < 0 || nl > (long)sizeof m->name - 1 || nl > m->size)
			return 0;

		if (fread(m->name, 1, (size_t)nl, f) != (size_t)nl)
			return 0;

		m->name[nl] = 0;
		m->offset += nl;
		m->size -= nl;
		/* ar_size covered the name too, so the padding is computed on
		 * the ORIGINAL size -- m->size + nl -- not on what is left. */
		m->next = pos + AR_HDRSZ + AR_PAD(m->size + nl);
		return 1;
	}

	m->next = m->offset + AR_PAD(m->size);

	/* System V decorates: names end at a "/", the string table is "//" and
	 * the symbol table is a bare "/".  A name of "/123" indexes the string
	 * table at byte 123, which is where names longer than 15 live. */
	if (!strcmp(m->name, "//") || !strncmp(m->name, "//              ", 16)) {
		m->is_strtab = 1;
		strcpy(m->name, "//");
		return 1;
	}

	if (m->name[0] == '/' && isdigit((unsigned char)m->name[1])) {
		long ix = strtol(m->name + 1, NULL, 10);

		if (strtab && ix >= 0 && ix < strtablen) {
			long k = 0;

			while (ix + k < strtablen && strtab[ix + k] != '/'
			       && strtab[ix + k] != '\n'
			       && k < (long)sizeof m->name - 1) {
				m->name[k] = strtab[ix + k];
				k++;
			}

			m->name[k] = 0;
			return 1;
		}
	}

	/* trim: System V ends a name with "/", everyone blank-pads to 16 */
	for (i = (int)strlen(m->name) - 1; i >= 0 && m->name[i] == ' '; i--)
		m->name[i] = 0;

	i = (int)strlen(m->name);

	if (i > 1 && m->name[i - 1] == '/')
		m->name[i - 1] = 0;

	if (!strcmp(m->name, "/") || !strcmp(m->name, "__.SYMDEF")
	    || !strcmp(m->name, "__.SYMDEF SORTED"))
		m->is_symtab = 1;

	return 1;
}

/* Where the first header sits, and the final say on which portable variant
 * this is.  System V and 4.4BSD are distinguished by what they DO, not by the
 * magic they share: a "//" member or a "/"-terminated name means System V, a
 * "#1/" prefix means 4.4BSD. */
static long
ar_first(FILE *f, enum ar_fmt *fmt)
{
	char h[AR_HDRSZ];
	long pos;

	if (*fmt == AR_OLD) {
		unsigned char b[2];

		if (old_is_vax(f))
			return 4;

		/* Not the 4-byte VAX magic: a 2-byte old archive this tool can
		 * name but not read.  0177555 is 6th-Edition, 0177545 PDP-11. */
		rewind(f);

		if (fread(b, 1, 2, f) == 2
		    && ((unsigned)b[0] | ((unsigned)b[1] << 8)) == AR_OLD_MAGIC_V6)
			die("6th-Edition archive (0177555 magic); pre-VAX, not for "
			    "this tool -- arcv(1) converted these to the V7 format");

		die("PDP-11 archive (2-byte magic, 26-byte headers); "
		    "this tool reads the VAX layout");
	}

	if (*fmt == AR_SYSV1) {
		unsigned char ah[AR_S1_HDRSZ];

		/* The symbol directory has no member header: it sits directly
		 * after the archive header, and ar_syms is the only thing that
		 * says how long it is.  Walking without skipping it reads the
		 * first symbol's name as a member name, which is exactly what
		 * it looks like -- eight plausible characters.  ar_syms is an
		 * ENTRY COUNT (AT&T 5.0 ar.h), each entry a fixed 12 bytes. */
		if (fseek(f, 0, SEEK_SET) == 0
		    && fread(ah, 1, sizeof ah, f) == sizeof ah)
			return AR_S1_HDRSZ + (long)be32(ah + 24) * AR_S1_SYMSZ;

		return AR_S1_HDRSZ;
	}

	pos = AR_SMAGIC;

	/* The portable family shares one magic, so the variant has to be read
	 * off what the members DO.  Scanning only the first one is not enough:
	 * an archive whose long names come later looks plain until you reach
	 * them, and calling it plain means truncating those names on the way
	 * back out.  So walk until a discriminator turns up or the archive ends.
	 */
	{
		long p = pos;
		int guard = 0;

		while (guard++ < 4096 && fseek(f, p, SEEK_SET) == 0
		       && fread(h, 1, AR_HDRSZ, f) == AR_HDRSZ
		       && !memcmp(h + ARH_FMAG, AR_FMAG, 2)) {
			long sz = ascii_field(h, ARH_SIZE, 10, 10);
			int i;

			if (!strncmp(h + ARH_NAME, "//", 2)) {
				*fmt = AR_SYSV;
				break;
			}

			if (!strncmp(h + ARH_NAME, AR_EFMT1, 3)) {
				*fmt = AR_BSDEXT;
				break;
			}

			for (i = 0; i < AR_NAMELEN && h[ARH_NAME + i] != ' '; i++)
				;

			if (i > 0 && h[ARH_NAME + i - 1] == '/') {
				*fmt = AR_SYSV; /* "name/" or the bare "/" symtab */
				break;
			}

			if (sz < 0)
				break;

			p += AR_HDRSZ + AR_PAD(sz);
		}
	}

	return pos;
}

/* Load the System V string table if there is one, so long names resolve. */
static char *
load_strtab(FILE *f, enum ar_fmt fmt, long first, long *len)
{
	struct ar_member m;
	char *buf;

	*len = 0;

	if (fmt != AR_SYSV || !read_member(f, fmt, first, &m, NULL, 0))
		return NULL;

	if (!m.is_strtab) {
		/* the symbol table comes first; the string table follows it */
		if (!m.is_symtab || !read_member(f, fmt, m.next, &m, NULL, 0)
		    || !m.is_strtab)
			return NULL;
	}

	if (m.size <= 0 || m.size > (1L << 24))
		return NULL;

	buf = malloc((size_t)m.size);

	if (!buf || fseek(f, m.offset, SEEK_SET) != 0
	    || fread(buf, 1, (size_t)m.size, f) != (size_t)m.size) {
		free(buf);
		return NULL;
	}

	*len = m.size;
	return buf;
}

/* ------------------------------------------------------------------ commands */

static int
want(int argc, char **argv, const char *name)
{
	int i;

	if (!argc)
		return 1;

	for (i = 0; i < argc; i++) {
		const char *b = strrchr(argv[i], '/');

		if (!strcmp(argv[i], name) || (b && !strcmp(b + 1, name)))
			return 1;
	}

	return 0;
}

static const char *
modestr(int mode)
{
	static char s[11];
	static const char *rwx[] = { "---", "--x", "-w-", "-wx",
				     "r--", "r-x", "rw-", "rwx" };

	s[0] = (mode & 040000) ? 'd' : '-';
	memcpy(s + 1, rwx[(mode >> 6) & 7], 3);
	memcpy(s + 4, rwx[(mode >> 3) & 7], 3);
	memcpy(s + 7, rwx[mode & 7], 3);
	s[10] = 0;
	return s;
}

/* Walk the archive, handing each member to `fn'.  Every command is this walk
 * with a different body, which is also why the format only has to be worked
 * out once. */
static void
walk(FILE *f, enum ar_fmt fmt, int argc, char **argv,
     void (*fn)(FILE *, const struct ar_member *))
{
	struct ar_member m;
	char *st;
	long stlen, pos = ar_first(f, &fmt);

	st = load_strtab(f, fmt, pos, &stlen);

	while (read_member(f, fmt, pos, &m, st, stlen)) {
		pos = m.next;

		if (m.is_symtab || m.is_strtab)
			continue; /* housekeeping, not a member the user named */

		if (want(argc, argv, m.name))
			fn(f, &m);
	}

	free(st);
}

static void
show(FILE *f, const struct ar_member *m)
{
	(void)f;

	if (!Verbose) {
		printf("%s\n", m->name);
		return;
	}

	{
		char t[32];
		time_t d = (time_t)m->date;
		struct tm *tm = localtime(&d);

		if (tm)
			strftime(t, sizeof t, "%b %e %H:%M %Y", tm);
		else
			strcpy(t, "?");

		printf("%s %d/%-4d %7ld %s %s\n", modestr(m->mode), m->uid,
		       m->gid, m->size, t, m->name);
	}
}

static void
copy_out(FILE *f, const struct ar_member *m, FILE *out)
{
	char buf[8192];
	long left = m->size;

	if (fseek(f, m->offset, SEEK_SET) != 0)
		die("seek: %s", strerror(errno));

	while (left > 0) {
		size_t n = (size_t)(left < (long)sizeof buf ? left : (long)sizeof buf);

		if (fread(buf, 1, n, f) != n)
			die("%s: short read", m->name);

		if (fwrite(buf, 1, n, out) != n)
			die("write: %s", strerror(errno));

		left -= (long)n;
	}
}

static void
print_one(FILE *f, const struct ar_member *m)
{
	if (Verbose)
		printf("\n<%s>\n\n", m->name);

	copy_out(f, m, stdout);
}

static void
extract_one(FILE *f, const struct ar_member *m)
{
	/* Extract under the member's BASENAME only.  A member name is normally a
	 * bare filename, but a hostile archive can carry "../x" or "/abs/x" (via
	 * the long-name `#1/' form or the old 14-char names), and writing it
	 * verbatim would let it drop files outside the current directory.  Taking
	 * the basename neutralizes both a leading "/" and any "../" path. */
	const char *slash = strrchr(m->name, '/');
	const char *name = slash ? slash + 1 : m->name;
	FILE *out;

	if (!*name || !strcmp(name, ".") || !strcmp(name, "..")) {
		fprintf(stderr, "%s: skipping member with unsafe name '%s'\n",
			Prog, m->name);
		return;
	}

	out = fopen(name, "wb");

	if (!out)
		die("%s: %s", name, strerror(errno));

	copy_out(f, m, out);
	fclose(out);

	if (m->mode)
		chmod(name, (mode_t)(m->mode & 07777));

	if (Preserve && m->date) { /* -o: give the file back the member's date */
		struct utimbuf ut;

		ut.actime = ut.modtime = (time_t)m->date;
		utime(name, &ut);
	}

	if (Verbose)
		printf("x - %s\n", m->name);
}

/* ------------------------------------------------------------------ writing
 *
 * Only the two formats a VAX toolchain would produce.  Emitting a System V
 * archive would mean writing a string table and a symbol table this tool does
 * not yet build, and half of one is worse than none.
 */
static void
put_old(FILE *out, const char *name, struct stat *sb, FILE *in)
{
	unsigned char h[AR_OLD_HDRSZ];
	const char *b = strrchr(name, '/');
	char buf[8192];
	long left = (long)sb->st_size;

	b = b ? b + 1 : name;
	memset(h, 0, sizeof h);
	strncpy((char *)h, b, AR_OLD_NAMELEN);
	ple32(h + 16, (uint32_t)sb->st_mtime);
	h[20] = (unsigned char)sb->st_uid;
	h[21] = (unsigned char)sb->st_gid;
	ple32(h + 24, (uint32_t)sb->st_mode);
	ple32(h + 28, (uint32_t)sb->st_size);
	fwrite(h, 1, sizeof h, out);

	while (left > 0) {
		size_t n = (size_t)(left < (long)sizeof buf ? left : (long)sizeof buf);

		if (fread(buf, 1, n, in) != n)
			die("%s: short read", name);

		fwrite(buf, 1, n, out);
		left -= (long)n;
	}

	if (sb->st_size & 1)
		fputc('\0', out); /* members start on even offsets */
}

static void
put_portable(FILE *out, const char *name, struct stat *sb, FILE *in)
{
	char h[AR_HDRSZ + 1];
	const char *b = strrchr(name, '/');
	char buf[8192];
	long left = (long)sb->st_size;

	b = b ? b + 1 : name;

	/* Blank-padded and not NUL-terminated: snprintf would put a NUL where
	 * ar_date begins, so the header is built with memset and memcpy. */
	memset(h, ' ', AR_HDRSZ);
	memcpy(h + ARH_NAME, b, strlen(b) > AR_NAMELEN ? AR_NAMELEN : strlen(b));

	{
		char t[32];
		int n;

		n = snprintf(t, sizeof t, "%ld", (long)sb->st_mtime);
		memcpy(h + ARH_DATE, t, (size_t)n);
		n = snprintf(t, sizeof t, "%u", (unsigned)sb->st_uid);
		memcpy(h + ARH_UID, t, (size_t)n);
		n = snprintf(t, sizeof t, "%u", (unsigned)sb->st_gid);
		memcpy(h + ARH_GID, t, (size_t)n);
		n = snprintf(t, sizeof t, "%o", (unsigned)(sb->st_mode & 07777));
		memcpy(h + ARH_MODE, t, (size_t)n);
		n = snprintf(t, sizeof t, "%ld", (long)sb->st_size);
		memcpy(h + ARH_SIZE, t, (size_t)n);
	}

	memcpy(h + ARH_FMAG, AR_FMAG, 2);
	fwrite(h, 1, AR_HDRSZ, out);

	while (left > 0) {
		size_t n = (size_t)(left < (long)sizeof buf ? left : (long)sizeof buf);

		if (fread(buf, 1, n, in) != n)
			die("%s: short read", name);

		fwrite(buf, 1, n, out);
		left -= (long)n;
	}

	if (sb->st_size & 1)
		fputc('\0', out);
}

/* ---- the three formats that need a plan before the first byte ------------
 *
 * old-vax and bsd-portable can be written a member at a time, because nothing
 * in a member's header depends on anything else.  The rest cannot:
 *
 *   bsd-extended  a long name goes INLINE, after the header and inside
 *                 ar_size, so only the member itself is affected -- still
 *                 streamable, just not obvious.
 *   sysv-portable long names live in a "//" member that must come FIRST, so
 *                 every name has to be known before anything is written.
 *   sysv1         the archive header at the front carries the symbol
 *                 directory's size, so that too must be decided up front.
 */

/* Copy a member's bytes verbatim, no padding. */
static void
copy_bytes(FILE *out, FILE *in, long size, const char *name)
{
	char buf[8192];
	long left = size;

	while (left > 0) {
		size_t n = (size_t)(left < (long)sizeof buf ? left : (long)sizeof buf);

		if (fread(buf, 1, n, in) != n)
			die("%s: short read", name);

		fwrite(buf, 1, n, out);
		left -= (long)n;
	}
}

/* Write one member's data, padded to an even offset.  `size' is the member's
 * WHOLE on-disk content, so a bsd-extended member passes name+data here (the
 * parity that matters is the total, not the data alone). */
static void
put_data(FILE *out, FILE *in, long size, const char *name)
{
	copy_bytes(out, in, size, name);

	if (size & 1)
		fputc('\0', out);
}

/* The 60-byte ASCII header from explicit fields, so a caller can pass a derived
 * name ("/17", "#1/23") and a member's own metadata regardless of whether it
 * came from a stat or from an existing archive.  Fields are blank-padded and
 * NOT NUL-terminated, so they are laid into a space-filled buffer with memcpy. */
static void
put_hdr_f(FILE *out, const char *name, long date, int uid, int gid,
	  int mode, long size)
{
	char h[AR_HDRSZ];
	char t[32];
	size_t nl = strlen(name);
	int n;

	memset(h, ' ', AR_HDRSZ);
	memcpy(h + ARH_NAME, name, nl > AR_NAMELEN ? AR_NAMELEN : nl);
	n = snprintf(t, sizeof t, "%ld", date);
	memcpy(h + ARH_DATE, t, (size_t)n);
	n = snprintf(t, sizeof t, "%u", (unsigned)uid);
	memcpy(h + ARH_UID, t, (size_t)n);
	n = snprintf(t, sizeof t, "%u", (unsigned)gid);
	memcpy(h + ARH_GID, t, (size_t)n);
	n = snprintf(t, sizeof t, "%o", (unsigned)(mode & 07777));
	memcpy(h + ARH_MODE, t, (size_t)n);
	n = snprintf(t, sizeof t, "%ld", size);
	memcpy(h + ARH_SIZE, t, (size_t)n);
	memcpy(h + ARH_FMAG, AR_FMAG, 2);
	fwrite(h, 1, AR_HDRSZ, out);
}

static void
put_ascii_hdr(FILE *out, const char *name, struct stat *sb, long size)
{
	put_hdr_f(out, name, (long)sb->st_mtime, (int)sb->st_uid,
		  (int)sb->st_gid, (int)sb->st_mode, size);
}

static const char *
basename_of(const char *p)
{
	const char *b = strrchr(p, '/');

	return b ? b + 1 : p;
}

static void
put_bsdext(FILE *out, const char *path, struct stat *sb, FILE *in)
{
	const char *b = basename_of(path);
	size_t nl = strlen(b);

	/* The Net/2+ ar writes a name inline when it fits in the 16-column field
	 * AND has no embedded blank (a blank would be indistinguishable from the
	 * field's own padding on the way back in); otherwise it goes long -- or,
	 * under -T, is truncated to 15 chars (ar's HDR3 "%-16.15s"), which is the
	 * one thing -T changes about the extended format. */
	if ((nl <= AR_NAMELEN && !strchr(b, ' ')) || Trunc) {
		char tn[AR_NAMELEN + 1];

		if (Trunc && (nl > AR_NAMELEN - 1 || strchr(b, ' '))) {
			memcpy(tn, b, AR_NAMELEN - 1);
			tn[AR_NAMELEN - 1] = 0;
			b = tn;
		}

		put_ascii_hdr(out, b, sb, (long)sb->st_size);
		put_data(out, in, (long)sb->st_size, b);
		return;
	}

	/* "#1/<len>", the name, then the data.  ar_size counts BOTH -- which is
	 * what makes the reader subtract the name before it seeks -- so the even
	 * padding is computed on the WHOLE member (name+data), not the data
	 * alone.  Getting that wrong shifts every following member by a byte. */
	{
		char tag[24];
		long total = (long)nl + (long)sb->st_size;

		snprintf(tag, sizeof tag, "%s%zu", AR_EFMT1, nl);
		put_ascii_hdr(out, tag, sb, total);
		fwrite(b, 1, nl, out);
		copy_bytes(out, in, (long)sb->st_size, b);

		if (total & 1)
			fputc('\0', out);
	}
}

/* A member in memory: either a slice of an existing archive (data points into
 * the file image, owned == NULL) or a file just read in (owned != NULL).  The
 * whole write side works from an array of these, so create and merge share one
 * code path and every format is produced the same way. */
struct amemb {
	char		name[256]; /* the undecorated member name */
	long		date;
	int		uid, gid, mode;
	const unsigned char *data; /* payload only -- no header, no "#1/" prefix */
	long		size;
	unsigned char  *owned;	   /* free() this if non-NULL (a file read in) */
};

static void
amemb_read_file(struct amemb *m, const char *path)
{
	struct stat sb;
	FILE *in = fopen(path, "rb");
	long left;

	if (!in || fstat(fileno(in), &sb) != 0)
		die("%s: %s", path, strerror(errno));

	snprintf(m->name, sizeof m->name, "%s", basename_of(path));
	m->date = (long)sb.st_mtime;
	m->uid = (int)sb.st_uid;
	m->gid = (int)sb.st_gid;
	m->mode = (int)sb.st_mode;
	m->size = (long)sb.st_size;
	m->owned = malloc((size_t)(m->size ? m->size : 1));

	if (!m->owned)
		die("out of memory");

	m->data = m->owned;

	for (left = m->size; left > 0; ) {
		size_t got = fread(m->owned + (m->size - left), 1, (size_t)left, in);

		if (got == 0)
			die("%s: short read", path);

		left -= (long)got;
	}

	fclose(in);
}

/* Write a whole archive from the member array, in the requested format.  This
 * is the one place bytes are laid down, so create and merge agree by
 * construction, and every format is produced here rather than in three separate
 * writers.  It reproduces exactly what the streaming writers emitted; the
 * regression suite and the host-ar cross-checks hold it to that. */
static void
write_archive(const char *arch, enum ar_fmt fmt, struct amemb *m, int n)
{
	FILE *out = fopen(arch, "wb");
	int i;

	if (!out)
		die("%s: %s", arch, strerror(errno));

	if (fmt == AR_OLD) {
		unsigned char mg[4];

		ple32(mg, AR_OLD_MAGIC);
		fwrite(mg, 1, 4, out);

		for (i = 0; i < n; i++) {
			unsigned char h[AR_OLD_HDRSZ];

			memset(h, 0, sizeof h);
			strncpy((char *)h, m[i].name, AR_OLD_NAMELEN);
			ple32(h + 16, (uint32_t)m[i].date);
			h[20] = (unsigned char)m[i].uid;
			h[21] = (unsigned char)m[i].gid;
			ple32(h + 24, (uint32_t)m[i].mode); /* full mode, as put_old did */
			ple32(h + 28, (uint32_t)m[i].size);
			fwrite(h, 1, sizeof h, out);
			fwrite(m[i].data, 1, (size_t)m[i].size, out);

			if (m[i].size & 1)
				fputc('\0', out);
		}

		fclose(out);
		return;
	}

	if (fmt == AR_SYSV1) {
		unsigned char h[AR_S1_HDRSZ];

		memset(h, 0, sizeof h);
		memcpy(h, AR_SYSV1MAG, AR_SYSV1MAGZ);
		pbe32(h + 20, (uint32_t)time(NULL));
		pbe32(h + 24, 0); /* no symbol directory -- vax11-ranlib fills it */
		fwrite(h, 1, sizeof h, out);

		for (i = 0; i < n; i++) {
			unsigned char mh[AR_S1_MEMSZ];

			memset(mh, 0, sizeof mh);
			strncpy((char *)mh, m[i].name, AR_S1_NAMLEN - 1);
			pbe32(mh + 16, (uint32_t)m[i].date);
			pbe32(mh + 20, (uint32_t)m[i].uid);
			pbe32(mh + 24, (uint32_t)m[i].gid);
			pbe32(mh + 28, (uint32_t)m[i].mode);
			pbe32(mh + 32, (uint32_t)m[i].size);
			fwrite(mh, 1, sizeof mh, out);
			fwrite(m[i].data, 1, (size_t)m[i].size, out);

			if (m[i].size & 1)
				fputc('\0', out);
		}

		fclose(out);
		return;
	}

	/* the portable family */
	fwrite(AR_MAGIC, 1, AR_SMAGIC, out);

	if (fmt == AR_SYSV) {
		/* the "//" string table, holding every name over 15 chars, comes
		 * first so a "/<offset>" name can point into it. */
		char *strtab = NULL;
		long slen = 0;

		for (i = 0; i < n; i++)
			if (strlen(m[i].name) > AR_NAMELEN - 1) {
				size_t nl = strlen(m[i].name);
				char *t = realloc(strtab, (size_t)slen + nl + 2);

				if (!t)
					die("out of memory");

				strtab = t;
				memcpy(strtab + slen, m[i].name, nl);
				slen += (long)nl;
				strtab[slen++] = '/';
				strtab[slen++] = '\n';
			}

		if (slen) {
			put_hdr_f(out, AR_SYSV_STR, 0, 0, 0, 0, slen);
			fwrite(strtab, 1, (size_t)slen, out);

			if (slen & 1)
				fputc('\n', out);
		}

		free(strtab);
	}

	{
		long soff = 0; /* running "//" offset, in member order */

		for (i = 0; i < n; i++) {
			const char *nm = m[i].name;
			size_t nl = strlen(nm);
			long total = m[i].size;

			if (fmt == AR_SYSV) {
				char dn[24];

				if (nl > AR_NAMELEN - 1) {
					snprintf(dn, sizeof dn, "/%ld", soff);
					soff += (long)nl + 2; /* name + "/\n" */
				}
				else
					snprintf(dn, sizeof dn, "%s/", nm);

				put_hdr_f(out, dn, m[i].date, m[i].uid, m[i].gid,
					  m[i].mode, m[i].size);
			}
			else if (fmt == AR_BSDEXT && !((nl <= AR_NAMELEN
				 && !strchr(nm, ' ')) || Trunc)) {
				char tag[24];

				total = (long)nl + m[i].size; /* "#1/" counts the name */
				snprintf(tag, sizeof tag, "%s%zu", AR_EFMT1, nl);
				put_hdr_f(out, tag, m[i].date, m[i].uid, m[i].gid,
					  m[i].mode, total);
				fwrite(nm, 1, nl, out);
			}
			else {
				char tn[AR_NAMELEN + 1];

				if (fmt == AR_BSDEXT && Trunc
				    && (nl > AR_NAMELEN - 1 || strchr(nm, ' '))) {
					memcpy(tn, nm, AR_NAMELEN - 1);
					tn[AR_NAMELEN - 1] = 0;
					nm = tn;
				}

				put_hdr_f(out, nm, m[i].date, m[i].uid, m[i].gid,
					  m[i].mode, m[i].size);
			}

			fwrite(m[i].data, 1, (size_t)m[i].size, out);

			if (total & 1)
				fputc('\0', out);
		}
	}

	fclose(out);
}

static void
cmd_create(const char *arch, enum ar_fmt fmt, int argc, char **argv)
{
	struct amemb *m = calloc((size_t)(argc ? argc : 1), sizeof *m);
	int i;

	if (!m)
		die("out of memory");

	for (i = 0; i < argc; i++) {
		amemb_read_file(&m[i], argv[i]);

		if (Verbose)
			printf("a - %s\n", argv[i]);
	}

	write_archive(arch, fmt, m, argc);

	for (i = 0; i < argc; i++)
		free(m[i].owned);

	free(m);
}

/* Read every real member of an archive into a freshly-allocated array, dropping
 * the housekeeping toc (a modifying op invalidates it; want_index rebuilds it).
 * The returned members' data points into *bufp, so the caller frees *bufp and
 * *stp along with the array.  Refines the format into *fmtp. */
static int
read_members(const char *arch, enum ar_fmt *fmtp, unsigned char **bufp,
	     char **stp, struct amemb **outp)
{
	FILE *f = fopen(arch, "rb");
	enum ar_fmt fmt;
	unsigned char *buf;
	long fsz, pos, stlen;
	char *st;
	struct ar_member mm;
	struct amemb *m;
	int cap, n = 0;

	if (!f)
		die("%s: %s", arch, strerror(errno));

	fmt = detect(f);

	if (fmt == AR_UNKNOWN)
		die("%s: not an archive", arch);

	fseek(f, 0, SEEK_END);
	fsz = ftell(f);
	rewind(f);
	buf = malloc((size_t)(fsz ? fsz : 1));

	if (!buf || fread(buf, 1, (size_t)fsz, f) != (size_t)fsz)
		die("%s: read", arch);

	pos = ar_first(f, &fmt);
	st = load_strtab(f, fmt, pos, &stlen);
	cap = (int)(fsz / AR_OLD_HDRSZ) + 16; /* smallest member is a 32-byte hdr */
	m = calloc((size_t)cap, sizeof *m);

	if (!m)
		die("out of memory");

	while (read_member(f, fmt, pos, &mm, st, stlen)) {
		pos = mm.next;

		if (mm.is_symtab || mm.is_strtab)
			continue;

		if (n >= cap)
			die("%s: too many members", arch);

		snprintf(m[n].name, sizeof m[n].name, "%s", mm.name);
		m[n].date = mm.date;
		m[n].uid = mm.uid;
		m[n].gid = mm.gid;
		m[n].mode = mm.mode;
		m[n].data = buf + mm.offset;
		m[n].size = mm.size;
		m[n].owned = NULL;
		n++;
	}

	fclose(f);
	*fmtp = fmt;
	*bufp = buf;
	*stp = st;
	*outp = m;
	return n;
}

/* ar m[abi]: reorder members in place.  A member is a contiguous byte range --
 * [its header .. the next header) -- so a move is purely a re-ordering of those
 * raw ranges: every header field, the data and the even-padding survive byte
 * for byte, which is exactly what a move should do.  It matters because a
 * one-pass loader scans an un-ranlib'd libc.a front to back, so 32V's own libc
 * build ends with two `ar ma' calls to seat exit/cleanup right after flsbuf. */
static void
cmd_move(const char *arch, char mod, const char *posname, int argc, char **argv)
{
	FILE *f = fopen(arch, "rb"), *out;
	enum ar_fmt fmt;
	unsigned char *buf;
	long fsz, prefix, pos, stlen;
	char *st;
	struct ar_member m;
	struct mslice { long start, end; int hk; char name[256]; } *sl;
	int *order, *moved, n = 0, no = 0, nmoved = 0, posidx = -1, i, k;

	if (!f)
		die("%s: %s", arch, strerror(errno));

	fmt = detect(f);

	if (fmt == AR_UNKNOWN)
		die("%s: not an archive", arch);

	fseek(f, 0, SEEK_END);
	fsz = ftell(f);
	rewind(f);
	buf = malloc((size_t)fsz);

	if (!buf || fread(buf, 1, (size_t)fsz, f) != (size_t)fsz)
		die("%s: read", arch);

	pos = ar_first(f, &fmt);
	prefix = pos;			/* the magic, ahead of any member */
	st = load_strtab(f, fmt, pos, &stlen);
	sl = malloc(sizeof *sl * 1024);
	order = malloc(sizeof *order * 1024);
	moved = malloc(sizeof *moved * 1024);

	if (!sl || !order || !moved)
		die("out of memory");

	while (read_member(f, fmt, pos, &m, st, stlen)) {
		if (n >= 1024)
			die("%s: too many members", arch);

		sl[n].start = pos;
		sl[n].end = m.next;
		sl[n].hk = m.is_symtab || m.is_strtab;
		snprintf(sl[n].name, sizeof sl[n].name, "%s", m.name);
		n++;
		pos = m.next;
	}

	fclose(f);

	for (k = 0; k < argc; k++) {		/* the members to move */
		int found = 0;

		for (i = 0; i < n; i++)
			if (!sl[i].hk && !strcmp(sl[i].name, argv[k])) {
				moved[nmoved++] = i;
				found = 1;
				break;
			}

		if (!found)
			die("%s: not in %s", argv[k], arch);
	}

	if (posname) {
		for (i = 0; i < n; i++)
			if (!sl[i].hk && !strcmp(sl[i].name, posname)) {
				posidx = i;
				break;
			}

		if (posidx < 0)
			die("%s: not in %s", posname, arch);
	}

	for (i = 0; i < n; i++)			/* housekeeping stays in front */
		if (sl[i].hk)
			order[no++] = i;

	for (i = 0; i < n; i++) {		/* real members, moved set spliced */
		int ism = 0;

		if (sl[i].hk)
			continue;

		for (k = 0; k < nmoved; k++)
			if (moved[k] == i)
				ism = 1;

		if (ism)
			continue;

		if (i == posidx && (mod == 'b' || mod == 'i'))
			for (k = 0; k < nmoved; k++)
				order[no++] = moved[k];

		order[no++] = i;

		if (i == posidx && mod == 'a')
			for (k = 0; k < nmoved; k++)
				order[no++] = moved[k];
	}

	if (!posname)				/* bare `m': move to the end */
		for (k = 0; k < nmoved; k++)
			order[no++] = moved[k];

	out = fopen(arch, "wb");

	if (!out)
		die("%s: %s", arch, strerror(errno));

	fwrite(buf, 1, (size_t)prefix, out);

	for (i = 0; i < no; i++)
		fwrite(buf + sl[order[i]].start, 1,
		       (size_t)(sl[order[i]].end - sl[order[i]].start), out);

	fclose(out);

	if (Verbose)
		for (k = 0; k < nmoved; k++)
			printf("m - %s\n", argv[k]);

	if (want_index(fmt)) /* a reorder shifts every member offset -> stale toc */
		run_ranlib(arch);

	free(buf);
	free(st);
	free(sl);
	free(order);
	free(moved);
}

/* ar d: delete the named members, keeping the rest.  Built as a member-list
 * rewrite so it works for every format -- a SysV delete rebuilds the "//" string
 * table and (via want_index) the "/" symbol index, which a raw byte-slice copy
 * could not do.  For the BSD forms the output is byte-identical to the survivors
 * either way; the toc is dropped and rebuilt only on -s. */
static void
cmd_delete(const char *arch, int argc, char **argv)
{
	enum ar_fmt fmt;
	unsigned char *buf;
	char *st;
	struct amemb *cur, *fin;
	int ncur, nfin = 0, i, k;

	ncur = read_members(arch, &fmt, &buf, &st, &cur);
	fin = calloc((size_t)(ncur ? ncur : 1), sizeof *fin);

	if (!fin)
		die("out of memory");

	for (i = 0; i < ncur; i++) {
		int del = 0;

		for (k = 0; k < argc; k++)
			if (!strcmp(cur[i].name, basename_of(argv[k]))) {
				del = 1;
				break;
			}

		if (del) {
			if (Verbose)
				printf("d - %s\n", cur[i].name);

			continue;
		}

		fin[nfin++] = cur[i];
	}

	write_archive(arch, fmt, fin, nfin);

	if (want_index(fmt))
		run_ranlib(arch);

	free(buf);
	free(st);
	free(cur);
	free(fin);
}

/* ar q: append the files to the end of the archive without reading, replacing,
 * or replacing anything -- the "quick" in quick-append; duplicate names are
 * allowed, unlike r.  On a nonexistent archive it is a create.  Built as a
 * member-list rewrite so the SysV forms (whose "//" table and "/" index must be
 * rebuilt) are handled too, not refused. */
static void
cmd_qappend(const char *arch, enum ar_fmt wfmt, int argc, char **argv)
{
	FILE *f = fopen(arch, "rb");
	enum ar_fmt fmt;
	unsigned char *buf;
	char *st;
	struct amemb *cur, *fin;
	int ncur, nfin = 0, i;

	if (!f) {
		cmd_create(arch, wfmt, argc, argv); /* nothing there yet: q == r */

		if (Mksym || wfmt == AR_SYSV || wfmt == AR_SYSV1)
			run_ranlib(arch);

		return;
	}

	fclose(f);
	ncur = read_members(arch, &fmt, &buf, &st, &cur);

	/* A bsd-extended archive with only short names reads as bsd-portable
	 * (there is no "#1/" to see), so an explicit -f bsd-extended is honoured
	 * to append a long name via "#1/" rather than truncate it -- the two are
	 * wire-compatible, a "#1/" member being legal in a "portable" archive. */
	if (fmt == AR_PORTABLE && wfmt == AR_BSDEXT)
		fmt = AR_BSDEXT;

	fin = calloc((size_t)(ncur + argc ? ncur + argc : 1), sizeof *fin);

	if (!fin)
		die("out of memory");

	for (i = 0; i < ncur; i++)
		fin[nfin++] = cur[i];

	for (i = 0; i < argc; i++) {
		amemb_read_file(&fin[nfin++], argv[i]); /* appended, dups and all */

		if (Verbose)
			printf("a - %s\n", argv[i]);
	}

	write_archive(arch, fmt, fin, nfin);

	if (want_index(fmt))
		run_ranlib(arch);

	for (i = ncur; i < nfin; i++)
		free(fin[i].owned); /* the appended files (existing members: NULL) */

	free(buf);
	free(st);
	free(cur);
	free(fin);
}

/* Rebuild the archive's symbol table by running vax11-ranlib on it, in whatever
 * format the archive is already written.  This is the split every one of these
 * universes used: the symbol/nlist knowledge lives in ranlib, and ar drives it
 * -- BSD had ranlib shell out to `ar' to insert __.SYMDEF; here it goes the
 * other way, ar calling ranlib, but the division of labour is the same.  We
 * prefer a vax11-ranlib sitting next to this binary, then fall back to PATH. */
static void
run_ranlib(const char *arch)
{
	const char *slash = strrchr(ArgV0, '/');
	char path[4096];
	pid_t pid;
	int st;

	if (slash)
		snprintf(path, sizeof path, "%.*s/vax11-ranlib",
			 (int)(slash - ArgV0), ArgV0);

	pid = fork();

	if (pid < 0)
		die("fork: %s", strerror(errno));

	if (pid == 0) {
		if (slash)
			execl(path, "vax11-ranlib", arch, (char *)NULL);

		execlp("vax11-ranlib", "vax11-ranlib", arch, (char *)NULL);
		fprintf(stderr, "%s: cannot run vax11-ranlib: %s\n",
			Prog, strerror(errno));
		_exit(127);
	}

	while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
		;

	if (!WIFEXITED(st) || WEXITSTATUS(st) != 0)
		die("vax11-ranlib failed on %s", arch);
}

/* ar r: replace named members in place and add the rest, merging into the
 * existing archive rather than starting over.  Classic ar's algorithm: walk the
 * members, replace one whose name matches a requested file (under -u, only if
 * the file is newer), keep the rest, then install the still-unplaced files at
 * the position (a/b/i posname) or at the end.  The whole thing is expressed as
 * a member list handed to write_archive, so every format merges the same way;
 * the stale symbol table is dropped and rebuilt by -s (run_ranlib). */
static void
cmd_replace(const char *arch, enum ar_fmt wfmt, char posmod, const char *posname,
	    int argc, char **argv)
{
	FILE *probe = fopen(arch, "rb");
	enum ar_fmt fmt;
	unsigned char *buf;
	char *st;
	struct amemb *cur, *neu, *fin;
	int ncur, nneu = 0, nfin = 0, i, k, posidx = -1;

	if (!probe) { /* nothing there yet: r == create */
		cmd_create(arch, wfmt, argc, argv);

		if (Mksym || wfmt == AR_SYSV || wfmt == AR_SYSV1)
			run_ranlib(arch);

		return;
	}

	fclose(probe);

	/* existing members, minus the housekeeping toc: a merge invalidates it,
	 * and want_index rebuilds it afterward. */
	ncur = read_members(arch, &fmt, &buf, &st, &cur);
	neu = calloc((size_t)(argc ? argc : 1), sizeof *neu);
	fin = calloc((size_t)(ncur + argc ? ncur + argc : 1), sizeof *fin);

	if (!neu || !fin)
		die("out of memory");

	for (k = 0; k < argc; k++) { /* replace-in-place, or set aside as new */
		struct amemb nm;
		int found = -1;

		amemb_read_file(&nm, argv[k]);

		for (i = 0; i < ncur; i++)
			if (!strcmp(cur[i].name, nm.name)) {
				found = i;
				break;
			}

		if (found >= 0) {
			if (Update && nm.date <= cur[found].date) {
				free(nm.owned); /* -u: existing is newer, keep it */
				continue;
			}

			free(cur[found].owned); /* was NULL for an existing slice */
			cur[found] = nm;	/* replace, keeping its position */

			if (Verbose)
				printf("r - %s\n", nm.name);
		}
		else {
			neu[nneu++] = nm;

			if (Verbose)
				printf("a - %s\n", nm.name);
		}
	}

	if (posname && posmod) /* where the new members go, if positioned */
		for (i = 0; i < ncur; i++)
			if (!strcmp(cur[i].name, posname)) {
				posidx = i;
				break;
			}

	for (i = 0; i < ncur; i++) { /* splice: existing order, new set inserted */
		if (i == posidx && (posmod == 'b' || posmod == 'i'))
			for (k = 0; k < nneu; k++)
				fin[nfin++] = neu[k];

		fin[nfin++] = cur[i];

		if (i == posidx && posmod == 'a')
			for (k = 0; k < nneu; k++)
				fin[nfin++] = neu[k];
	}

	if (posidx < 0) /* no position (or posname absent): new members go last */
		for (k = 0; k < nneu; k++)
			fin[nfin++] = neu[k];

	write_archive(arch, fmt, fin, nfin);

	if (want_index(fmt))
		run_ranlib(arch);

	for (i = 0; i < nfin; i++)
		free(fin[i].owned); /* frees the replaced + new file buffers */

	free(buf);
	free(st);
	free(cur);
	free(neu);
	free(fin);
}

static void
usage(void)
{
	fprintf(stderr,
		"usage: %s d|t|p|x [vo] archive [member ...]\n"
		"       %s r[abi]|q [vcusT] [-f FORMAT] [posname] archive file ...\n"
		"       %s m[abi] [v] [posname] archive member ...\n"
		"       %s -i archive          identify the format and stop\n"
		"       ops: r replace/merge  q quick-append  d delete  m move\n"
		"            t table  p print  x extract\n"
		"       mods: v verbose  o restore mtime (x)  u replace-if-newer (r)\n"
		"             s build symbol table (via vax11-ranlib)  a/b/i position\n"
		"             T truncate long names instead of \"#1/\"  c/l/n accepted\n"
		"       FORMAT: old-vax bsd-portable bsd-extended sysv-portable sysv1\n",
		Prog, Prog, Prog, Prog);
	exit(2);
}

int
main(int argc, char **argv)
{
	enum ar_fmt fmt, wfmt = AR_PORTABLE;
	const char *arch;
	char op = 0, posmod = 0;
	FILE *f;
	int i = 1;

	if (argc > 0)
		ArgV0 = argv[0];

	if (argc < 3)
		usage();

	if (!strcmp(argv[1], "-i")) {
		f = fopen(argv[2], "rb");

		if (!f)
			die("%s: %s", argv[2], strerror(errno));

		fmt = detect(f);

		if (fmt == AR_UNKNOWN)
			die("%s: not an archive", argv[2]);

		ar_first(f, &fmt); /* refines portable -> sysv / bsd-extended */
		printf("%s: %s\n", argv[2], ar_fmt_name(fmt));
		fclose(f);
		return 0;
	}

	/* The classic ar takes its key as the first word, with modifiers glued
	 * on: "tv", "xv".  Accept that rather than requiring a dash. */
	{
		const char *k = argv[i++];

		for (; *k; k++)
			switch (*k) {
			case 't': case 'p': case 'x': case 'r': case 'm':
			case 'd': case 'q':
				op = *k;
				break;

			case 'a': case 'b': case 'i':
				posmod = *k; /* move/insert relative to posname */
				break;

			case 'o':
				Preserve = 1; /* restore mtime on extract */
				break;

			case 'T':
				Trunc = 1; /* truncate long names, don't "#1/" them */
				break;

			case 'v':
				Verbose = 1;
				break;

			case 'u':
				Update = 1; /* r: replace only if the file is newer */
				break;

			case 's':
				Mksym = 1; /* (re)build the symtab via vax11-ranlib */
				break;

			/* Recognised for command-line compatibility with the vintage
			 * ar(1)s but with nothing to do here: c (create) -- r/q create
			 * already; l (local temp dir); n (no-op even on the originals). */
			case 'c': case 'l': case 'n':
			case '-':
				break;

			default:
				usage();
			}
	}

	if (!op)
		usage();

	if (i < argc && !strcmp(argv[i], "-f")) {
		if (++i >= argc)
			usage();

		if (!strcmp(argv[i], "old") || !strcmp(argv[i], "old-vax"))
			wfmt = AR_OLD;
		else if (!strcmp(argv[i], "portable") || !strcmp(argv[i], "bsd-portable"))
			wfmt = AR_PORTABLE;
		else if (!strcmp(argv[i], "bsd-extended"))
			wfmt = AR_BSDEXT;
		else if (!strcmp(argv[i], "sysv") || !strcmp(argv[i], "sysv-portable"))
			wfmt = AR_SYSV;
		else if (!strcmp(argv[i], "sysv1"))
			wfmt = AR_SYSV1;
		else
			die("-f: want old-vax, bsd-portable, bsd-extended, "
			    "sysv-portable or sysv1");

		i++;
	}

	{
		const char *posname = NULL;

		/* m and r take an optional position: `ar ma posname arch member'.
		 * (q always appends; d/t/p/x take no position.) */
		if ((op == 'm' || op == 'r') && posmod) {
			if (i >= argc)
				usage();

			posname = argv[i++];
		}

		if (i >= argc)
			usage();

		arch = argv[i++];

		if (op == 'm') {
			cmd_move(arch, posmod, posname, argc - i, argv + i);
			return 0;
		}

		if (op == 'r') {
			cmd_replace(arch, wfmt, posmod, posname, argc - i, argv + i);
			return 0;
		}
	}

	if (op == 'q') {
		cmd_qappend(arch, wfmt, argc - i, argv + i);
		return 0;
	}

	if (op == 'd') {
		cmd_delete(arch, argc - i, argv + i);
		return 0;
	}

	f = fopen(arch, "rb");

	if (!f)
		die("%s: %s", arch, strerror(errno));

	fmt = detect(f);

	if (fmt == AR_UNKNOWN)
		die("%s: not an archive", arch);

	walk(f, fmt, argc - i, argv + i,
	     op == 't' ? show : op == 'p' ? print_one : extract_one);
	fclose(f);
	return 0;
}
