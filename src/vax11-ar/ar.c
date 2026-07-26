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

#include "vaxar.h"

static const char *Prog = "vax11-ar";
static int Verbose;

const char *
ar_fmt_name(enum ar_fmt f)
{
	switch (f) {
	case AR_OLD:	  return "old-vax";
	case AR_PORTABLE: return "bsd-portable";
	case AR_BSDEXT:	  return "bsd-extended";
	case AR_SYSV1:	  return "sysv1";
	case AR_SYSV:	  return "sysv-portable";
	default:	  return "unknown";
	}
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

	if (n >= 2 && ((unsigned)b[0] | ((unsigned)b[1] << 8)) == AR_OLD_MAGIC)
		return AR_OLD; /* PDP-11 layout; ar_first() will reject it */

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
		if (!old_is_vax(f))
			die("PDP-11 archive (2-byte magic, 26-byte headers); "
			    "this tool reads the VAX layout");

		return 4;
	}

	pos = (*fmt == AR_SYSV1) ? AR_SYSV1MAGZ : AR_SMAGIC;

	if (fseek(f, pos, SEEK_SET) == 0 && fread(h, 1, AR_HDRSZ, f) == AR_HDRSZ
	    && !memcmp(h + ARH_FMAG, AR_FMAG, 2)) {
		if (!strncmp(h + ARH_NAME, "//", 2)
		    || !strncmp(h + ARH_NAME, "/ ", 2)
		    || !strncmp(h + ARH_NAME, "/               ", 16))
			*fmt = AR_SYSV;
		else if (!strncmp(h + ARH_NAME, AR_EFMT1, 3))
			*fmt = AR_BSDEXT;
		else {
			int i;

			for (i = 0; i < AR_NAMELEN && h[ARH_NAME + i] != ' '; i++)
				;

			if (i > 0 && h[ARH_NAME + i - 1] == '/')
				*fmt = AR_SYSV;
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
	FILE *out = fopen(m->name, "wb");

	if (!out)
		die("%s: %s", m->name, strerror(errno));

	copy_out(f, m, out);
	fclose(out);

	if (m->mode)
		chmod(m->name, (mode_t)(m->mode & 07777));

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

static void
cmd_create(const char *arch, enum ar_fmt fmt, int argc, char **argv)
{
	FILE *out = fopen(arch, "wb");
	int i;

	if (!out)
		die("%s: %s", arch, strerror(errno));

	if (fmt == AR_OLD) {
		unsigned char mg[4];

		ple32(mg, AR_OLD_MAGIC);
		fwrite(mg, 1, 4, out);
	}
	else
		fwrite(AR_MAGIC, 1, AR_SMAGIC, out);

	for (i = 0; i < argc; i++) {
		struct stat sb;
		FILE *in = fopen(argv[i], "rb");

		if (!in || stat(argv[i], &sb) != 0)
			die("%s: %s", argv[i], strerror(errno));

		if (fmt == AR_OLD)
			put_old(out, argv[i], &sb, in);
		else
			put_portable(out, argv[i], &sb, in);

		fclose(in);

		if (Verbose)
			printf("a - %s\n", argv[i]);
	}

	fclose(out);
}

static void
usage(void)
{
	fprintf(stderr,
		"usage: %s t|p|x [v] archive [member ...]\n"
		"       %s r [v] [-f old|portable] archive file ...\n"
		"       %s -i archive\n",
		Prog, Prog, Prog);
	exit(2);
}

int
main(int argc, char **argv)
{
	enum ar_fmt fmt, wfmt = AR_PORTABLE;
	const char *arch;
	char op = 0;
	FILE *f;
	int i = 1;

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
			case 't': case 'p': case 'x': case 'r':
				op = *k;
				break;

			case 'v':
				Verbose = 1;
				break;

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

		if (!strcmp(argv[i], "old"))
			wfmt = AR_OLD;
		else if (!strcmp(argv[i], "portable"))
			wfmt = AR_PORTABLE;
		else
			die("-f: only `old' and `portable' can be written");

		i++;
	}

	if (i >= argc)
		usage();

	arch = argv[i++];

	if (op == 'r') {
		cmd_create(arch, wfmt, argc - i, argv + i);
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
