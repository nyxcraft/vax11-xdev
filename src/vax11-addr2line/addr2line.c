/*
 * vax11-addr2line -- an address to a function, and to a source line where the
 * object still says one.
 *
 * usage: vax11-addr2line [-e file] [-f] [-C] [-a] [addr ...]
 *          -e  the object to consult (default a.out)
 *          -f  print the function name as well
 *          -a  echo the address first
 *          -C  accepted and ignored: nothing here mangles names
 *
 * Debug information is where the personalities diverge most, because they do
 * not merely encode it differently -- they put it in different places:
 *
 *   a.out   STABS, carried IN the symbol table.  A debugger entry is an
 *           ordinary nlist with a type outside the N_TYPE mask: N_SO names the
 *           source file, N_SLINE carries a line in n_desc and its address in
 *           n_value, N_FUN names a function.  Nothing is compressed and there
 *           is no separate section, so the same table nm reads has the answer.
 *   ELF     DWARF, in .debug_line, which is a bytecode for a line-number state
 *           machine and a different undertaking.  Not decoded here; said so
 *           rather than reported as "no line", which would be a lie about a
 *           file that plainly has the information.
 *
 * Function attribution needs neither.  The nearest preceding text symbol is
 * the enclosing function in any of the three formats, which is why -f works on
 * everything and the line number does not.
 */
#include <sys/stat.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vaxobj.h"

static const char *Prog = "vax11-addr2line";
static int Fflag, Aflag;

/* stabs types that matter here; the rest are type and scope description */
#define N_SO	0x64 /* source file name */
#define N_SOL	0x84 /* included source file */
#define N_SLINE 0x44 /* line number: n_desc = line, n_value = address */
#define N_FUN	0x24 /* function name */

static unsigned char *D;
static long	      N;
static struct vo_exec E;
static int	      HasDwarf;

/* The enclosing function: the defined text symbol with the greatest value not
 * above the target.  Works for every format because it needs only a symbol
 * table, which is also why it keeps working when the debug entries are gone. */
static int
func_at(uint32_t addr, char *out, size_t outsz)
{
	long i, ns = vo_nsyms(&E);
	uint32_t best = 0;
	int found = 0;

	for (i = 0; i < ns; i++) {
		struct vo_sym s;
		int istext;

		if (!vo_sym_at(D, N, &E, i, &s) || !s.name[0])
			continue;

		if (E.fmt == VO_ELF32) {
			/* Any symbol in an executable section, not only STT_FUNC:
			 * NetBSD's hand-written crt symbols _init and _fini are
			 * STT_NOTYPE, so a FUNC-only test skipped them and blamed
			 * the previous function for an address inside them.  The
			 * section-based letter (T/t) is exactly nm's text view,
			 * and matches what the a.out path does with N_TEXT. */
			char c = vo_typechar_elf_sec(D, N, &E, &s);

			istext = (c == 'T' || c == 't');
		}
		else {
			if (s.type & VO_N_STAB)
				continue; /* a debug entry, not a text symbol */

			istext = ((s.type & VO_N_TYPE) == VO_N_TEXT);
		}

		if (!istext || s.value > addr)
			continue;

		if (!found || s.value >= best) {
			best = s.value;
			snprintf(out, outsz, "%s", s.name);
			found = 1;
		}
	}

	return found;
}

/* The source line, from stabs.  N_SO sets the file; N_SLINE entries carry the
 * line in n_desc and the address in n_value.  The answer is the last N_SLINE
 * at or below the address, with the file that was current when it was seen. */
static int
line_at(uint32_t addr, char *file, size_t fsz, int *line)
{
	long i, ns = vo_nsyms(&E);
	char cur[256] = "";
	uint32_t best = 0;
	int found = 0;

	if (E.fmt == VO_ELF32)
		return 0;

	for (i = 0; i < ns; i++) {
		struct vo_sym s;

		if (!vo_sym_at(D, N, &E, i, &s))
			continue;

		if (s.type == N_SO || s.type == N_SOL) {
			if (s.name[0])
				snprintf(cur, sizeof cur, "%s", s.name);

			continue;
		}

		if (s.type != N_SLINE || s.value > addr)
			continue;

		if (!found || s.value >= best) {
			best = s.value;
			*line = s.desc;
			snprintf(file, fsz, "%s", cur[0] ? cur : "??");
			found = 1;
		}
	}

	return found;
}

static void
translate(const char *text)
{
	uint32_t addr = (uint32_t)strtoul(text, NULL, 0);
	char fn[256], file[256];
	int line = 0;

	if (Aflag)
		printf("0x%08x\n", addr);

	if (Fflag) {
		if (func_at(addr, fn, sizeof fn))
			printf("%s\n", fn);
		else
			printf("??\n");
	}

	if (line_at(addr, file, sizeof file, &line))
		printf("%s:%d\n", file, line);
	else if (HasDwarf)
		printf("??:0   (DWARF in .debug_line is not decoded)\n");
	else
		printf("??:0\n");
}

int
main(int argc, char **argv)
{
	const char *path = "a.out";
	struct stat sb;
	FILE *f;
	int i = 1;

	for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
		if (!strcmp(argv[i], "-e") && i + 1 < argc)
			path = argv[++i];
		else {
			const char *o = argv[i] + 1;

			for (; *o; o++)
				switch (*o) {
				case 'f': Fflag = 1; break;
				case 'a': Aflag = 1; break;
				case 'C': break; /* nothing here is mangled */
				default:
					fprintf(stderr, "usage: %s [-e file] "
						"[-f] [-a] [addr ...]\n", Prog);
					return 2;
				}
		}
	}

	if (stat(path, &sb) != 0 || !(f = fopen(path, "rb"))) {
		fprintf(stderr, "%s: %s: %s\n", Prog, path, strerror(errno));
		return 1;
	}

	N = (long)sb.st_size;
	D = malloc((size_t)(N ? N : 1));

	if (!D || fread(D, 1, (size_t)N, f) != (size_t)N) {
		fprintf(stderr, "%s: %s: read failed\n", Prog, path);
		return 1;
	}

	fclose(f);

	if (!vo_detect(D, N, &E)) {
		fprintf(stderr, "%s: %s: not a VAX object\n", Prog, path);
		return 1;
	}

	/* Look for DWARF so the "no line" answer can distinguish "this file has
	 * none" from "this file has some I cannot read". */
	if (E.fmt == VO_ELF32 && E.shnum > 0 && E.shstrndx > 0
	    && E.shstrndx < E.shnum) {
		long ss = E.shoff + E.shstrndx * E.shentsize, stroff = 0, k;

		if (ss + VO_SHDRSZ <= N)
			stroff = (long)vo_le32(D + ss + 16);

		for (k = 0; stroff && k < E.shnum; k++) {
			long sh = E.shoff + k * E.shentsize;
			uint32_t nmo;
			char nm[32];
			long j = 0;

			if (sh + VO_SHDRSZ > N)
				break;

			nmo = vo_le32(D + sh);

			while (stroff + (long)nmo + j < N && D[stroff + nmo + j]
			       && j < (long)sizeof nm - 1)
				nm[j] = (char)D[stroff + nmo + j], j++;

			nm[j] = 0;

			if (!strncmp(nm, ".debug_line", 11)) {
				HasDwarf = 1;
				break;
			}
		}
	}

	if (i < argc) {
		for (; i < argc; i++)
			translate(argv[i]);
	}
	else {
		char buf[128];

		while (fgets(buf, sizeof buf, stdin))
			translate(buf);
	}

	return 0;
}
