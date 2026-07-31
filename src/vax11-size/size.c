/*
 * vax11-size -- segment sizes, across the object personalities and in both
 * report styles.
 *
 * usage: vax11-size [-A|-B] [-d|-o|-x] file ...
 *          -B  Berkeley: one line per file, text/data/bss and a total (default)
 *          -A  System V: one line per section, with addresses
 *          -d -o -x  decimal, octal or hexadecimal
 *
 * Two personalities meet here rather than one.  The OBJECT can be either a.out
 * flavour or ELF, which decides where the sizes come from; and the REPORT has
 * its own split, because Berkeley size(1) and System V size(1) disagree about
 * what the answer even looks like -- three numbers and a total, or a row per
 * section.  Both are provided under the flags the originals used.
 *
 * Where the numbers come from differs more than it looks:
 *
 *   a.out  a_text, a_data and a_bss are FIELDS.  The header states the sizes,
 *          and nothing has to be added up.
 *   ELF    there are no such fields.  A section counts as text if it is
 *          allocated and executable, as data if allocated and writable, and as
 *          bss if it occupies no file space -- so the three numbers are sums
 *          over the section table, and a file with no section headers (a
 *          stripped executable can still have program headers) yields nothing
 *          rather than a wrong zero.
 */
#include <sys/stat.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vaxar.h"
#include "vaxobj.h"

static const char *Prog = "vax11-size";
static int Sysv;
static char Radix = 'd';
static int Printed;

static void
num(char *b, size_t bs, unsigned long v)
{
	if (Radix == 'o')
		snprintf(b, bs, "0%lo", v);
	else if (Radix == 'x')
		snprintf(b, bs, "0x%lx", v);
	else
		snprintf(b, bs, "%lu", v);
}

/* One section's contribution, for the System V report and for the sums. */
struct sect {
	char	 name[32];
	unsigned long size, addr;
};

static void
report(struct sect *s, int ns, unsigned long text, unsigned long data,
       unsigned long bss, const char *file, const char *member)
{
	char a[32], b[32], c[32], d[32], e[32];
	unsigned long total = text + data + bss;
	int i;

	if (Sysv) {
		unsigned long stot = 0;

		printf("%s%s%s%s  :\n", file, member ? "(" : "",
		       member ? member : "", member ? ")" : "");
		printf("%-24s %-12s %s\n", "section", "size", "addr");

		/* The System V total is the sum of every section listed, not
		 * text+data+bss: for ELF that includes non-loaded sections
		 * (.comment, .ident, .gnu_debuglink) and so can exceed it. */
		for (i = 0; i < ns; i++) {
			num(a, sizeof a, s[i].size);
			num(b, sizeof b, s[i].addr);
			printf("%-24s %-12s %s\n", s[i].name, a, b);
			stot += s[i].size;
		}

		num(a, sizeof a, stot);
		printf("%-24s %s\n\n", "Total", a);
		return;
	}

	if (!Printed) {
		/* Under -o the total column becomes octal and is labelled
		 * "oct", matching size(1); -x and the default keep "dec". */
		printf("%7s %7s %7s %7s %7s %s\n", "text", "data", "bss",
		       Radix == 'o' ? "oct" : "dec", "hex", "filename");
		Printed = 1;
	}

	num(a, sizeof a, text);
	num(b, sizeof b, data);
	num(c, sizeof c, bss);
	if (Radix == 'o')
		snprintf(d, sizeof d, "%lo", total);
	else
		snprintf(d, sizeof d, "%lu", total);
	snprintf(e, sizeof e, "%lx", total);
	printf("%7s %7s %7s %7s %7s %s", a, b, c, d, e, file);

	if (member)
		printf("(%s)", member);

	putchar('\n');
}

static void
do_object(const unsigned char *d, long n, const char *file, const char *member)
{
	struct vo_exec e;
	struct sect s[256];
	unsigned long text = 0, data = 0, bss = 0;
	int ns = 0;

	if (!vo_detect(d, n, &e)) {
		fprintf(stderr, "%s: %s%s%s%s: not a VAX object\n", Prog, file,
			member ? "(" : "", member ? member : "",
			member ? ")" : "");
		return;
	}

	if (e.fmt == VO_ELF32) {
		long i;

		if (!e.shnum) {
			/* No section table -- a fully stripped executable can
			 * still carry program headers, but they describe what
			 * to LOAD, not text against data.  Reporting zeros
			 * would read as an empty file. */
			fprintf(stderr, "%s: %s: no section headers; sizes "
				"cannot be attributed\n", Prog, file);
			return;
		}

		for (i = 0; i < e.shnum; i++) {
			long sh = e.shoff + i * e.shentsize;
			uint32_t ty, fl, sz, ad;

			if (sh + VO_SHDRSZ > n)
				break;

			ty = vo_le32(d + sh + 4);
			fl = vo_le32(d + sh + 8);
			ad = vo_le32(d + sh + 12);
			sz = vo_le32(d + sh + 20);

			/* Berkeley text/data/bss: allocated sections only, split
			 * by flag.  Allocated read-only (rodata) counts as text,
			 * the way size(1) sums it. */
			if (fl & VO_SHF_ALLOC) {
				if (ty == VO_SHT_NOBITS)
					bss += sz;
				else if (fl & VO_SHF_EXECINSTR)
					text += sz;
				else if (fl & VO_SHF_WRITE)
					data += sz;
				else
					text += sz;
			}

			/* System V lists every section the format exposes: all
			 * but the index-0 null entry and the non-allocated
			 * symbol/string tables (.symtab/.strtab/.shstrtab), which
			 * are folded into the symbol table rather than shown.
			 * Zero-size sections (e.g. .note.GNU-stack) ARE listed --
			 * so the listing, and its Total, are not limited to the
			 * loaded segments. */
			if (Sysv && i > 0
			    && !((ty == VO_SHT_SYMTAB || ty == VO_SHT_STRTAB)
				 && !(fl & VO_SHF_ALLOC))
			    && ns < (int)(sizeof s / sizeof *s)) {
				long ss, stroff = 0, k = 0;
				uint32_t nmo;

				s[ns].size = sz;
				s[ns].addr = ad;
				s[ns].name[0] = 0;

				if (e.shstrndx > 0 && e.shstrndx < e.shnum) {
					ss = e.shoff + e.shstrndx * e.shentsize;

					if (ss + VO_SHDRSZ <= n)
						stroff = (long)vo_le32(d + ss + 16);
				}

				nmo = vo_le32(d + sh);

				while (stroff && stroff + (long)nmo + k < n
				       && d[stroff + nmo + k]
				       && k < (long)sizeof s[ns].name - 1)
					s[ns].name[k] = (char)d[stroff + nmo + k], k++;

				s[ns].name[k] = 0;
				ns++;
			}
		}
	}
	else {
		text = e.text;
		data = e.data;
		bss = e.bss;

		if (Sysv) {
			/* a.out has no section table; these are the header's
			 * own three fields, named the way size(1) names them. */
			snprintf(s[0].name, sizeof s[0].name, ".text");
			s[0].size = text;
			s[0].addr = 0;
			snprintf(s[1].name, sizeof s[1].name, ".data");
			s[1].size = data;
			s[1].addr = text;
			snprintf(s[2].name, sizeof s[2].name, ".bss");
			s[2].size = bss;
			s[2].addr = text + data;
			ns = 3;
		}
	}

	report(s, ns, text, data, bss, file, member);
}

static void
do_archive(const unsigned char *d, long n, const char *file)
{
	long p, first;
	enum ar_fmt fmt = AR_PORTABLE;

	if (!memcmp(d, AR_MAGIC, AR_SMAGIC))
		first = AR_SMAGIC;
	else if (n >= AR_S1_HDRSZ && !memcmp(d, AR_SYSV1MAG, AR_SYSV1MAGZ))
		/* ENTRY COUNT (AT&T 5.0 ar.h), 12 bytes each; the n>=AR_S1_HDRSZ
		 * guard makes the d[24..27] read below in bounds (magic = 4 bytes) */
		fmt = AR_SYSV1,
		first = AR_S1_HDRSZ
			+ (long)(((uint32_t)d[24] << 24) | ((uint32_t)d[25] << 16)
				 | ((uint32_t)d[26] << 8) | d[27]) * AR_S1_SYMSZ;
	else
		fmt = AR_OLD, first = 4;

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
			size = (long)(((uint32_t)d[p + 32] << 24)
				      | ((uint32_t)d[p + 33] << 16)
				      | ((uint32_t)d[p + 34] << 8) | d[p + 35]);
			hdr = AR_S1_MEMSZ;
		}
		else {
			char sz[11];
			int k;

			if (p + AR_HDRSZ > n
			    || memcmp(d + p + ARH_FMAG, AR_FMAG, 2))
				break;

			memcpy(name, d + p + ARH_NAME, AR_NAMELEN);
			name[AR_NAMELEN] = 0;

			for (k = AR_NAMELEN - 1; k >= 0 && name[k] == ' '; k--)
				name[k] = 0;

			k = (int)strlen(name);

			if (k > 1 && name[k - 1] == '/')
				name[k - 1] = 0;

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
			case 'A': Sysv = 1; break;
			case 'B': Sysv = 0; break;
			case 'd': Radix = 'd'; break;
			case 'o': Radix = 'o'; break;
			case 'x': Radix = 'x'; break;
			default:
				fprintf(stderr,
					"usage: %s [-A|-B] [-d|-o|-x] file ...\n",
					Prog);
				return 2;
			}
	}

	if (i >= argc) {
		fprintf(stderr, "usage: %s [-A|-B] [-d|-o|-x] file ...\n", Prog);
		return 2;
	}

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

		if (!d || fread(d, 1, (size_t)n, f) != (size_t)n) {
			fprintf(stderr, "%s: %s: read failed\n", Prog, argv[i]);
			fclose(f);
			continue;
		}

		fclose(f);

		if (n >= 8
		    && (!memcmp(d, AR_MAGIC, AR_SMAGIC)
			|| !memcmp(d, AR_SYSV1MAG, AR_SYSV1MAGZ)
			|| vo_le32(d) == AR_OLD_MAGIC))
			do_archive(d, n, argv[i]);
		else
			do_object(d, n, argv[i], NULL);

		free(d);
	}

	return 0;
}
