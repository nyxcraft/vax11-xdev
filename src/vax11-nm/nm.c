/*
 * vax11-nm -- list the symbols in a VAX object, or in every member of an
 * archive, whichever personality it was built by.
 *
 * usage: vax11-nm [-agnoprux] file ...
 *
 * The formats differ in ways that do not announce themselves.  Both a.out
 * headers are 32 bytes and both begin 0407/0410/0413, but System III spends
 * bytes 2..3 on a_stamp where BSD's magic is four bytes wide, and its symbol
 * entries are 16 bytes with the name inside them where BSD's are 12 with an
 * index into a string table.  Reading one as the other does not fail; it walks
 * at the wrong stride and reads names from a table that is not there.  So the
 * format is detected and cross-checked -- see vaxobj.h -- rather than assumed.
 */
#include <sys/stat.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vaxar.h"
#include "vaxobj.h"

static const char *Prog = "vax11-nm";
static int Aflag, Gflag, Nflag, Oflag, Pflag, Rflag, Uflag, Xflag, Many;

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

struct ent {
	char	 name[256];
	uint32_t value;
	char	 t;
	int	 defined;
};

static int
cmp_name(const void *a, const void *b)
{
	return strcmp(((const struct ent *)a)->name, ((const struct ent *)b)->name);
}

static int
cmp_value(const void *a, const void *b)
{
	const struct ent *x = a, *y = b;

	if (x->value != y->value)
		return x->value < y->value ? -1 : 1;

	return strcmp(x->name, y->name);
}

/* Print one object's symbols.  `tag' names the archive member when there is
 * one, so a symbol can be traced back to the file that defines it. */
static void
do_object(const unsigned char *d, long n, const char *file, const char *tag)
{
	struct vo_exec e;
	struct ent *v;
	long i, ns, k = 0;

	if (!vo_detect(d, n, &e)) {
		if (!Many)
			fprintf(stderr, "%s: %s: not a VAX object\n", Prog,
				tag ? tag : file);

		return;
	}

	ns = vo_nsyms(&e);
	v = calloc((size_t)(ns ? ns : 1), sizeof *v);

	if (!v)
		die("out of memory");

	for (i = 0; i < ns; i++) {
		struct vo_sym s;

		if (!vo_sym_at(d, n, &e, i, &s))
			continue;

		if (e.fmt == VO_ELF32) {
			int styp = s.type & 0xf, bind = (s.type >> 4) & 0xf;

			/* SECTION and FILE entries name a section or the source
			 * file, not a symbol; nm(1) leaves them out unless
			 * asked for everything. */
			if ((styp == 3 || styp == 4) && !Aflag)
				continue;

			if (Gflag && bind == VO_STB_LOCAL)
				continue;
		}
		else {
			if ((s.type & VO_N_STAB) && !Aflag)
				continue; /* debugger entries only with -a */

			if (!(s.type & VO_N_EXT) && Gflag)
				continue;
		}

		v[k].t = (e.fmt == VO_ELF32) ? vo_typechar_elf_sec(d, n, &e, &s)
					     : vo_typechar(&s);
		v[k].value = s.value;
		/* `w' is a weak UNDEFINED and has no value to show, the same as
		 * `U'; `W' is a weak definition and does.  Printing a zero for
		 * the undefined one reads as "defined at address 0". */
		v[k].defined = (v[k].t != 'U' && v[k].t != 'w');

		if (Uflag && v[k].defined)
			continue;

		if (!s.name[0])
			continue;

		snprintf(v[k].name, sizeof v[k].name, "%s", s.name);
		k++;
	}

	if (!Pflag)
		qsort(v, (size_t)k, sizeof *v, Nflag ? cmp_value : cmp_name);

	if (Rflag) {
		long a, b;

		for (a = 0, b = k - 1; a < b; a++, b--) {
			struct ent t = v[a];

			v[a] = v[b];
			v[b] = t;
		}
	}

	if ((Many || tag) && k)
		printf("\n%s%s%s%s:\n", file, tag ? "(" : "", tag ? tag : "",
		       tag ? ")" : "");

	for (i = 0; i < k; i++) {
		if (Oflag)
			printf("%s%s%s%s: ", file, tag ? "(" : "",
			       tag ? tag : "", tag ? ")" : "");

		if (v[i].defined)
			printf("%08x %c %s\n", v[i].value, v[i].t, v[i].name);
		else
			printf("%8s %c %s\n", "", v[i].t, v[i].name);
	}

	free(v);
}

/* An archive: walk it with the same rules vax11-ar uses, and hand each member
 * that is an object to do_object.  Long-name resolution is skipped here -- nm
 * reports the member name for orientation, and a truncated one still orients. */
static void
do_archive(const unsigned char *d, long n, const char *file)
{
	long p, first;
	enum ar_fmt fmt = AR_PORTABLE;

	if (!memcmp(d, AR_MAGIC, AR_SMAGIC))
		first = AR_SMAGIC;
	else if (n >= 4 && vo_le32(d) == AR_OLD_MAGIC)
		fmt = AR_OLD, first = 4;
	else if (n >= AR_S1_HDRSZ && !memcmp(d, AR_SYSV1MAG, AR_SYSV1MAGZ))
		/* ar_syms is an ENTRY COUNT (AT&T 5.0 ar.h), each entry 12 bytes,
		 * so the first member is that many entries past the header.  The
		 * n >= AR_S1_HDRSZ guard is what makes the d[24..27] read below in
		 * bounds -- the magic match alone only guarantees 4 bytes. */
		fmt = AR_SYSV1, first = AR_S1_HDRSZ + (long)((uint32_t)d[24] << 24
					| (uint32_t)d[25] << 16
					| (uint32_t)d[26] << 8 | d[27]) * AR_S1_SYMSZ;
	else
		return;

	for (p = first; p < n;) {
		char name[64];
		long size, hdr;

		if (fmt == AR_OLD) {
			if (p + AR_OLD_HDRSZ > n)
				break;

			memcpy(name, d + p, AR_OLD_NAMELEN);
			name[AR_OLD_NAMELEN] = 0;
			size = (long)vo_le32(d + p + 28);
			hdr = AR_OLD_HDRSZ;
		}
		else if (fmt == AR_SYSV1) {
			if (p + AR_S1_MEMSZ > n || !d[p])
				break;

			memcpy(name, d + p, AR_S1_NAMLEN);
			name[AR_S1_NAMLEN] = 0;
			size = (long)((uint32_t)d[p + 32] << 24
				      | (uint32_t)d[p + 33] << 16
				      | (uint32_t)d[p + 34] << 8 | d[p + 35]);
			hdr = AR_S1_MEMSZ;
		}
		else {
			char sz[11];
			int i;

			if (p + AR_HDRSZ > n
			    || memcmp(d + p + ARH_FMAG, AR_FMAG, 2))
				break;

			memcpy(name, d + p + ARH_NAME, AR_NAMELEN);
			name[AR_NAMELEN] = 0;

			for (i = AR_NAMELEN - 1; i >= 0 && name[i] == ' '; i--)
				name[i] = 0;

			i = (int)strlen(name);

			if (i > 1 && name[i - 1] == '/')
				name[i - 1] = 0;

			memcpy(sz, d + p + ARH_SIZE, 10);
			sz[10] = 0;
			size = strtol(sz, NULL, 10);
			hdr = AR_HDRSZ;
		}

		if (size < 0 || p + hdr + size > n)
			break;

		if (strcmp(name, AR_BSD_SYM) && strcmp(name, "/")
		    && strcmp(name, "//") && strcmp(name, "__.SYMDEF SORTED"))
			do_object(d + p + hdr, size, file, name);

		p += hdr + AR_PAD(size);
	}
}

int
main(int argc, char **argv)
{
	int i = 1;

	for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
		const char *o = argv[i] + 1;

		for (; *o; o++)
			switch (*o) {
			case 'a': Aflag = 1; break;
			case 'g': Gflag = 1; break;
			case 'n': Nflag = 1; break;
			case 'o': Oflag = 1; break;
			case 'p': Pflag = 1; break;
			case 'r': Rflag = 1; break;
			case 'u': Uflag = 1; break;
			case 'x': Xflag = 1; break;
			default:
				fprintf(stderr,
					"usage: %s [-agnoprux] file ...\n", Prog);
				return 2;
			}
	}

	if (i >= argc) {
		fprintf(stderr, "usage: %s [-agnoprux] file ...\n", Prog);
		return 2;
	}

	Many = (argc - i) > 1;

	for (; i < argc; i++) {
		struct stat sb;
		FILE *f = fopen(argv[i], "rb");
		unsigned char *d;
		long n;

		if (!f || stat(argv[i], &sb) != 0) {
			fprintf(stderr, "%s: %s: %s\n", Prog, argv[i],
				strerror(errno));
			continue;
		}

		n = (long)sb.st_size;
		d = malloc((size_t)(n ? n : 1));

		if (!d || fread(d, 1, (size_t)n, f) != (size_t)n)
			die("%s: read failed", argv[i]);

		fclose(f);

		if (n >= 8 && (!memcmp(d, AR_MAGIC, AR_SMAGIC)
			       || !memcmp(d, AR_SYSV1MAG, AR_SYSV1MAGZ)
			       || vo_le32(d) == AR_OLD_MAGIC))
			do_archive(d, n, argv[i]);
		else
			do_object(d, n, argv[i], NULL);

		free(d);
	}

	return 0;
}
