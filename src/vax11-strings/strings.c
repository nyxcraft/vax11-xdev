/*
 * vax11-strings -- printable strings from a VAX object, from the sections that
 * actually hold them.
 *
 * usage: vax11-strings [-a] [-d] [-f] [-n LEN] [-t d|o|x] file ...
 *          -a  scan the whole file, headers and symbol table included
 *          -d  only the data section
 *          -n  minimum run length (default 4)
 *          -t  print the offset, in decimal, octal or hex
 *          -f  print the file (and archive member) name on each line
 *
 * A plain byte scan over an a.out file is mostly noise, and the noise is not
 * random: an object's SYMBOL table is a dense block of printable names, so
 * scanning the whole file reports every function and variable in the program
 * as though it were a string the program contains.  On a small object the
 * symbol names can outnumber the real strings several to one.
 *
 * So the default is to read the header and scan only what gets loaded -- text
 * and data -- skipping the symbol table, the string table and the relocation.
 * -a restores the whole-file behaviour, which is what a plain scan gives and is
 * still what you want when the header is damaged or the format unknown.
 *
 * Both a.out personalities are understood, which matters here for a reason
 * beyond tidiness: the two disagree about where the symbol table STARTS, so a
 * tool that guessed wrong would either scan into the symbols or stop short of
 * the end of the data.
 */
#include <sys/stat.h>
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vaxar.h"
#include "vaxobj.h"

static const char *Prog = "vax11-strings";
static int Aflag, Dflag, Fflag, Minlen = 4;
static char Tradix;

/* One region worth scanning, and what it is called in the report. */
struct region {
	long	    off, len;
	const char *what;
};

static void
scan(const unsigned char *d, long off, long len, const char *what,
     const char *file, const char *member)
{
	long i, start = -1;

	for (i = 0; i <= len; i++) {
		int c = (i < len) ? d[off + i] : 0;
		int ok = (c == '\t') || (c >= 0x20 && c < 0x7f);

		if (ok) {
			if (start < 0)
				start = i;

			continue;
		}

		if (start >= 0 && i - start >= Minlen) {
			long n = i - start;

			if (Fflag) {
				printf("%s", file);

				if (member)
					printf("(%s)", member);

				printf(":%s ", what);
			}

			if (Tradix == 'd')
				printf("%7ld ", off + start);
			else if (Tradix == 'o')
				printf("%7lo ", off + start);
			else if (Tradix == 'x')
				printf("%7lx ", off + start);

			fwrite(d + off + start, 1, (size_t)n, stdout);
			putchar('\n');
		}

		start = -1;
	}
}

static void
do_object(const unsigned char *d, long n, const char *file, const char *member)
{
	struct vo_exec e;
	struct region r[2];
	int nr = 0, i;

	/* Detect FIRST: e.fmt is not filled in until vo_detect has run, and
	 * testing it before that reads an uninitialised field -- which is how
	 * the ELF branch below silently never ran. */
	if (!Aflag && vo_detect(d, n, &e) && e.fmt == VO_ELF32 && e.shnum > 0) {
		/* ELF says which sections are loaded and which occupy no file
		 * space, so the choice is read rather than inferred: SHF_ALLOC
		 * and not SHT_NOBITS.  That excludes .symtab and .strtab, which
		 * are the blocks of printable names a plain scan would report
		 * as though the program contained them. */
		long i;

		for (i = 0; i < e.shnum; i++) {
			long sh = e.shoff + i * e.shentsize;
			uint32_t ty, fl, off, sz, nmo;
			char sname[64];
			long k = 0, stroff = 0;

			if (sh + VO_SHDRSZ > n)
				break;

			ty = vo_le32(d + sh + 4);
			fl = vo_le32(d + sh + 8);
			off = vo_le32(d + sh + 16);
			sz = vo_le32(d + sh + 20);

			if (!(fl & VO_SHF_ALLOC) || ty == VO_SHT_NOBITS || !sz)
				continue;

			if (Dflag && (fl & VO_SHF_EXECINSTR))
				continue;

			if ((long)off + (long)sz > n)
				continue;

			/* name the section, so -f says where a string came from */
			sname[0] = 0;

			if (e.shstrndx > 0 && e.shstrndx < e.shnum) {
				long ss = e.shoff + e.shstrndx * e.shentsize;

				if (ss + VO_SHDRSZ <= n)
					stroff = (long)vo_le32(d + ss + 16);
			}

			nmo = vo_le32(d + sh);

			while (stroff && stroff + (long)nmo + k < n
			       && d[stroff + nmo + k] && k < (long)sizeof sname - 1)
				sname[k] = (char)d[stroff + nmo + k], k++;

			sname[k] = 0;
			scan(d, (long)off, (long)sz, sname[0] ? sname : "alloc",
			     file, member);
		}

		return;
	}

	if (Aflag || !vo_detect(d, n, &e) || e.fmt == VO_ELF32) {
		/* Unrecognised, or asked for wholesale: the plain scan.  Saying
		 * so is better than reporting nothing from a file that clearly
		 * has strings in it. */
		scan(d, 0, n, "file", file, member);
		return;
	}

	if (!Dflag) {
		r[nr].off = e.txtoff;
		r[nr].len = (long)e.text;
		r[nr].what = "text";
		nr++;
	}

	r[nr].off = e.txtoff + (long)e.text;
	r[nr].len = (long)e.data;
	r[nr].what = "data";
	nr++;

	for (i = 0; i < nr; i++)
		if (r[i].len > 0 && r[i].off + r[i].len <= n)
			scan(d, r[i].off, r[i].len, r[i].what, file, member);
}

/* Archives: scan each member, so a library reports the strings its objects
 * carry rather than the archive's own bookkeeping. */
static void
do_archive(const unsigned char *d, long n, const char *file)
{
	long p, first;
	enum ar_fmt fmt = AR_PORTABLE;

	if (!memcmp(d, AR_MAGIC, AR_SMAGIC))
		first = AR_SMAGIC;
	else if (!memcmp(d, AR_SYSV1MAG, AR_SYSV1MAGZ))
		/* ar_syms is an ENTRY COUNT (AT&T 5.0 ar.h), each entry 12 bytes */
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

		/* The symbol directory is a list of names by construction --
		 * reporting it would be the same mistake as scanning an object's
		 * symbol table, one level up. */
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
		if (!strcmp(argv[i], "-n") && i + 1 < argc)
			Minlen = atoi(argv[++i]);
		else if (!strcmp(argv[i], "-t") && i + 1 < argc)
			Tradix = argv[++i][0];
		else {
			const char *o = argv[i] + 1;

			for (; *o; o++)
				switch (*o) {
				case 'a': Aflag = 1; break;
				case 'd': Dflag = 1; break;
				case 'f': Fflag = 1; break;
				default:
					fprintf(stderr, "usage: %s [-adf] "
						"[-n LEN] [-t d|o|x] file ...\n",
						Prog);
					return 2;
				}
		}
	}

	if (i >= argc || Minlen < 1) {
		fprintf(stderr,
			"usage: %s [-adf] [-n LEN] [-t d|o|x] file ...\n", Prog);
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

		if (!Aflag && n >= 8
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
