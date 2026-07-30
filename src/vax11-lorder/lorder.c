/*
 * vax11-lorder -- list dependencies among VAX object files.
 *
 * usage: vax11-lorder file ...
 *
 * Output is pairs for tsort(1).  Every input object is first paired with
 * itself so an isolated object survives the sort; "a.o b.o" says that a.o
 * references a symbol b.o defines (text or data, and for ELF read-only data
 * too -- the letters BSD's and NetBSD's lorder match, respectively).
 *
 * The historical lorder is a shell pipeline over nm, sed, sort and join.
 * Reading the objects here removes that dependency chain and avoids making
 * nm's display format an interface.  vaxobj.h normalises System III,
 * BSD/Ultrix and ELF32/VAX symbols.  Archive walking follows vax11-nm.
 */
#include <sys/stat.h>

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vaxar.h"
#include "vaxobj.h"

#define NHASH 1021

struct name {
	char	     *s;
	struct name *next;
};

struct symbol {
	char	      *name;
	struct name  *refs;
	struct name  *defs;
	struct symbol *next;
};

static const char *Prog = "vax11-lorder";
static struct symbol *Hash[NHASH];
static int Errors;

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

static void *
xmalloc(size_t n)
{
	void *p = malloc(n ? n : 1);

	if (!p)
		die("out of memory");
	return p;
}

static char *
xstrdup(const char *s)
{
	char *p = strdup(s);

	if (!p)
		die("out of memory");
	return p;
}

static unsigned
hashname(const char *s)
{
	unsigned h = 0;

	while (*s)
		h = h * 33 + (unsigned char)*s++;
	return h % NHASH;
}

static struct symbol *
getsymbol(const char *name)
{
	unsigned h = hashname(name);
	struct symbol *s;

	for (s = Hash[h]; s; s = s->next)
		if (!strcmp(s->name, name))
			return s;

	s = xmalloc(sizeof *s);
	memset(s, 0, sizeof *s);
	s->name = xstrdup(name);
	s->next = Hash[h];
	Hash[h] = s;
	return s;
}

/* join(1) produced every reference/definition pair.  Keep duplicate input
 * names and multiple definitions observable; ld diagnoses the latter. */
static void
addname(struct name **head, const char *label)
{
	struct name *n = xmalloc(sizeof *n);

	n->s = xstrdup(label);
	n->next = *head;
	*head = n;
}

static void
do_object(const unsigned char *d, long n, const char *label)
{
	struct vo_exec e;
	long i, ns;

	printf("%s %s\n", label, label);
	if (!vo_detect(d, n, &e)) {
		fprintf(stderr, "%s: %s: not a VAX object\n", Prog, label);
		Errors = 1;
		return;
	}

	ns = vo_nsyms(&e);
	for (i = 0; i < ns; i++) {
		struct vo_sym sy;
		char t;

		if (!vo_sym_at(d, n, &e, i, &sy) || !sy.name[0])
			continue;

		t = (e.fmt == VO_ELF32)
			    ? vo_typechar_elf_sec(d, n, &e, &sy)
			    : vo_typechar(&sy);

		/* A global definition satisfies a reference and so orders one
		 * object before another.  For a.out that is text or data (the
		 * BSD/System III lorder matched exactly T and D); ELF adds a
		 * global in read-only data (R) or small data (G), which is what
		 * NetBSD's lorder matches.  A common symbol (C) is tentative
		 * storage, not a definition, and is deliberately not counted. */
		if (t == 'U')
			addname(&getsymbol(sy.name)->refs, label);
		else if (t == 'T' || t == 'D'
			 || (e.fmt == VO_ELF32 && (t == 'R' || t == 'G')))
			addname(&getsymbol(sy.name)->defs, label);
	}
}

static uint32_t
be32(const unsigned char *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
	       | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* Treat each ordinary archive member as a graph node.  System V // long-name
 * resolution is unnecessary for period VAX objects and vax11-nm also omits
 * it; BSD #1/ names live with the member and are cheap to decode here. */
static void
do_archive(const unsigned char *d, long n, const char *file)
{
	enum ar_fmt fmt = AR_PORTABLE;
	long p, first;

	if (n >= AR_SMAGIC && !memcmp(d, AR_MAGIC, AR_SMAGIC))
		first = AR_SMAGIC;
	else if (n >= 4 && vo_le32(d) == AR_OLD_MAGIC)
		fmt = AR_OLD, first = 4;
	else if (n >= AR_S1_HDRSZ
		 && !memcmp(d, AR_SYSV1MAG, AR_SYSV1MAGZ))
		/* ar_syms is an ENTRY COUNT (AT&T 5.0 ar.h), each entry 12 bytes */
		fmt = AR_SYSV1, first = AR_S1_HDRSZ + (long)be32(d + 24) * AR_S1_SYMSZ;
	else {
		fprintf(stderr, "%s: %s: not a VAX object or archive\n",
			Prog, file);
		Errors = 1;
		return;
	}

	for (p = first; p < n;) {
		char name[256], label[512];
		long size, rawsize, hdr, dataoff;

		memset(name, 0, sizeof name);
		if (fmt == AR_OLD) {
			if (p + AR_OLD_HDRSZ > n)
				break;
			memcpy(name, d + p, AR_OLD_NAMELEN);
			rawsize = (long)vo_le32(d + p + 28);
			hdr = AR_OLD_HDRSZ;
		}
		else if (fmt == AR_SYSV1) {
			if (p + AR_S1_MEMSZ > n || !d[p])
				break;
			memcpy(name, d + p, AR_S1_NAMLEN);
			rawsize = (long)be32(d + p + 32);
			hdr = AR_S1_MEMSZ;
		}
		else {
			char sz[11];
			int i;

			if (p + AR_HDRSZ > n
			    || memcmp(d + p + ARH_FMAG, AR_FMAG, 2))
				break;
			memcpy(name, d + p + ARH_NAME, AR_NAMELEN);
			for (i = AR_NAMELEN - 1; i >= 0 && name[i] == ' '; i--)
				name[i] = 0;
			memcpy(sz, d + p + ARH_SIZE, 10);
			sz[10] = 0;
			rawsize = strtol(sz, NULL, 10);
			hdr = AR_HDRSZ;
		}

		if (rawsize < 0 || p + hdr + rawsize > n)
			break;
		size = rawsize;
		dataoff = p + hdr;

		if (fmt != AR_OLD && fmt != AR_SYSV1
		    && !strncmp(name, AR_EFMT1, strlen(AR_EFMT1))) {
			char *ep;
			long namelen = strtol(name + strlen(AR_EFMT1), &ep, 10);

			if (*ep == 0 && namelen > 0 && namelen < (long)sizeof name
			    && namelen <= size) {
				memcpy(name, d + dataoff, (size_t)namelen);
				name[namelen] = 0;
				dataoff += namelen;
				size -= namelen;
			}
		}
		else if (fmt != AR_OLD && fmt != AR_SYSV1) {
			size_t len = strlen(name);

			if (len > 1 && name[len - 1] == '/')
				name[len - 1] = 0;
		}

		if (strcmp(name, AR_BSD_SYM) && strcmp(name, "/")
		    && strcmp(name, "//") && strcmp(name, "__.SYMDEF SORTED")) {
			snprintf(label, sizeof label, "%s(%s)", file, name);
			do_object(d + dataoff, size, label);
		}
		p += hdr + AR_PAD(rawsize);
	}

	if (p != n) {
		fprintf(stderr, "%s: %s: malformed archive\n", Prog, file);
		Errors = 1;
	}
}

static void
do_file(const char *path)
{
	struct stat sb;
	unsigned char *d;
	FILE *f;
	long n;

	f = fopen(path, "rb");
	if (!f || stat(path, &sb) != 0) {
		fprintf(stderr, "%s: %s: %s\n", Prog, path, strerror(errno));
		if (f)
			fclose(f);
		Errors = 1;
		return;
	}

	n = (long)sb.st_size;
	d = xmalloc((size_t)n);
	if (fread(d, 1, (size_t)n, f) != (size_t)n) {
		fprintf(stderr, "%s: %s: read failed\n", Prog, path);
		fclose(f);
		free(d);
		Errors = 1;
		return;
	}
	fclose(f);

	if (n >= AR_SMAGIC && !memcmp(d, AR_MAGIC, AR_SMAGIC))
		do_archive(d, n, path);
	else if (n >= 4 && (!memcmp(d, AR_SYSV1MAG, AR_SYSV1MAGZ)
			    || vo_le32(d) == AR_OLD_MAGIC))
		do_archive(d, n, path);
	else
		do_object(d, n, path);
	free(d);
}

static void
print_edges(void)
{
	int i;

	for (i = 0; i < NHASH; i++) {
		struct symbol *s;

		for (s = Hash[i]; s; s = s->next) {
			struct name *r, *d;

			for (r = s->refs; r; r = r->next)
				for (d = s->defs; d; d = d->next)
					printf("%s %s\n", r->s, d->s);
		}
	}
}

int
main(int argc, char **argv)
{
	int i;

	if (argc < 2) {
		fprintf(stderr, "usage: %s file ...\n", Prog);
		return 1;
	}
	for (i = 1; i < argc; i++)
		do_file(argv[i]);
	print_edges();
	return Errors;
}
