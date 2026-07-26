/*
 * vax11-objdump -- show what is in a VAX object or archive, in whichever
 * personality it was built by.
 *
 * usage: vax11-objdump [-a] [-f] [-h] [-t] [-r] [-x] file ...
 *          -a  archive member headers      -f  the exec header
 *          -h  the segments and their sizes -t  the symbol table
 *          -r  relocation                  -x  all of the above
 *
 * Disassembly is deliberately absent: vax11-das already does that from the
 * same shared operand model, and a second decoder that drifted from it would
 * be worse than none.
 */
#include <sys/stat.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "vaxar.h"
#include "vaxobj.h"

static const char *Prog = "vax11-objdump";
static int Aflag, Fflag, Hflag, Tflag, Rflag, Dflag;
static char Daspath[1200];

/* Find vax11-das.  It sits beside this binary in a build tree, which is the
 * case that matters; $VAX11_DAS overrides for anyone who has moved it, and the
 * PATH is the last resort.  Located rather than assumed, because a disassembly
 * silently missing is worse than one that fails loudly. */
static void
find_das(const char *argv0)
{
	const char *env = getenv("VAX11_DAS");
	const char *slash;

	if (env && *env) {
		snprintf(Daspath, sizeof Daspath, "%s", env);
		return;
	}

	slash = strrchr(argv0, '/');

	if (slash) {
		snprintf(Daspath, sizeof Daspath, "%.*s/vax11-das",
			 (int)(slash - argv0), argv0);

		if (!access(Daspath, X_OK))
			return;
	}

	snprintf(Daspath, sizeof Daspath, "vax11-das");
}

/* Hand the file to vax11-das in its objdump-compatible mode and pass the
 * result through.  Not a second decoder: there is exactly one, and this is the
 * reason objdump has no -d of its own to drift from it.  das's own banner
 * lines are dropped -- objdump has already printed its header. */
static void
disassemble(const char *path)
{
	char cmd[2600];
	FILE *p;
	char line[1024];

	snprintf(cmd, sizeof cmd, "'%s' -O '%s'", Daspath, path);
	p = popen(cmd, "r");

	if (!p) {
		fprintf(stderr, "%s: cannot run %s\n", Prog, Daspath);
		return;
	}

	printf("\nDisassembly of section .text:\n");

	while (fgets(line, sizeof line, p))
		if (line[0] != ';' && strncmp(line, ".text", 5)
		    && strncmp(line, ".data", 5))
			fputs(line, stdout);

	if (pclose(p) != 0)
		fprintf(stderr, "%s: %s failed on %s\n", Prog, Daspath, path);
}

static void
dump_object(const unsigned char *d, long n, const char *file, const char *tag)
{
	struct vo_exec e;
	long i;

	if (!vo_detect(d, n, &e)) {
		fprintf(stderr, "%s: %s: not a VAX object\n", Prog, tag ? tag : file);
		return;
	}

	printf("\n%s%s%s%s:     file format %s\n", file, tag ? "(" : "",
	       tag ? tag : "", tag ? ")" : "", vo_fmt_name(e.fmt));

	if (e.fmt == VO_ELF32)
		return;

	if (Fflag) {
		printf("\nexec header:\n");
		printf("  magic     0%o%s\n", e.magic,
		       e.magic == 0407   ? " (OMAGIC, impure)"
		       : e.magic == 0410 ? " (NMAGIC, read-only text)"
					 : " (ZMAGIC, demand paged)");

		/* Only System III has this field; printing it unconditionally
		 * would invent one for BSD, where those two bytes are the top
		 * half of a 4-byte magic. */
		if (e.fmt == VO_AOUT_SYS3)
			printf("  stamp     0x%04x\n", e.stamp);

		printf("  entry     0x%08x\n", e.entry);
		printf("  text off  %ld%s\n", e.txtoff,
		       e.magic == 0413 ? "  (page-aligned by the format)" : "");
	}

	if (Hflag) {
		printf("\nsegments:\n");
		printf("  %-8s %10s %10s\n", "name", "size", "file off");
		printf("  %-8s %10u %10ld\n", "text", e.text, e.txtoff);
		printf("  %-8s %10u %10ld\n", "data", e.data,
		       e.txtoff + (long)e.text);
		printf("  %-8s %10u %10s\n", "bss", e.bss, "-");
		printf("  %-8s %10u %10ld\n", "symtab", e.syms, e.symoff);
		printf("  %-8s %10u %10ld\n", "text rel", e.trsize,
		       e.txtoff + (long)e.text + (long)e.data);
		printf("  %-8s %10u %10ld\n", "data rel", e.drsize,
		       e.txtoff + (long)e.text + (long)e.data + (long)e.trsize);
	}

	if (Tflag) {
		long ns = vo_nsyms(&e);

		printf("\nsymbols (%ld, %d bytes each%s):\n", ns,
		       e.fmt == VO_AOUT_BSD ? VO_NL_BSD : VO_NL_SYS3,
		       e.fmt == VO_AOUT_BSD ? ", names in a string table"
					    : ", names inline");

		for (i = 0; i < ns; i++) {
			struct vo_sym s;

			if (!vo_sym_at(d, n, &e, i, &s))
				continue;

			printf("  %08x %c  %-6s %s\n", s.value, vo_typechar(&s),
			       (s.type & VO_N_STAB) ? "debug" : "", s.name);
		}
	}

	if (Rflag) {
		long base = e.txtoff + (long)e.text + (long)e.data;
		int seg;

		for (seg = 0; seg < 2; seg++) {
			uint32_t sz = seg ? e.drsize : e.trsize;
			long off = seg ? base + (long)e.trsize : base;

			printf("\n%s relocation (%u entries):\n",
			       seg ? "data" : "text", sz / VO_RELSZ);

			for (i = 0; i + VO_RELSZ <= (long)sz; i += VO_RELSZ) {
				struct vo_reloc r;
				struct vo_sym s;

				if (off + i + VO_RELSZ > n)
					break;

				vo_reloc_at(d, off + i, &r);
				printf("  %08x  %s %d-byte%s", r.address,
				       r.pcrel ? "pcrel" : "abs  ",
				       1 << r.length, r.offset ? " off" : "");

				if (r.extern_ && vo_sym_at(d, n, &e,
							   (long)r.symbolnum, &s))
					printf("  extern %s\n", s.name);
				else if (r.extern_)
					printf("  extern #%u\n", r.symbolnum);
				else
					printf("  segment %u\n", r.symbolnum);
			}
		}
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
			case 'f': Fflag = 1; break;
			case 'h': Hflag = 1; break;
			case 't': Tflag = 1; break;
			case 'r': Rflag = 1; break;
			case 'd': Dflag = 1; break;
			case 'x': Aflag = Fflag = Hflag = Tflag = Rflag = 1; break;
			default:
				fprintf(stderr,
					"usage: %s [-adfhtrx] file ...\n", Prog);
				return 2;
			}
	}

	find_das(argv[0]);

	if (i >= argc || !(Aflag | Fflag | Hflag | Tflag | Rflag | Dflag)) {
		if (i < argc)
			Fflag = Hflag = 1; /* a bare invocation shows the shape */
		else {
			fprintf(stderr, "usage: %s [-adfhtrx] file ...\n", Prog);
			return 2;
		}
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

		if (n >= 8 && !memcmp(d, AR_MAGIC, AR_SMAGIC)) {
			long p = AR_SMAGIC;

			printf("In archive %s:\n", argv[i]);

			while (p + AR_HDRSZ <= n
			       && !memcmp(d + p + ARH_FMAG, AR_FMAG, 2)) {
				char nm[32], sz[11];
				long size;
				int k;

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

				if (Aflag)
					printf("  %-18s %8ld bytes at %ld\n", nm,
					       size, p + AR_HDRSZ);

				if (strcmp(nm, AR_BSD_SYM) && strcmp(nm, "/")
				    && strcmp(nm, "//"))
					dump_object(d + p + AR_HDRSZ, size,
						    argv[i], nm);

				p += AR_HDRSZ + AR_PAD(size);
			}
		}
		else {
			dump_object(d, n, argv[i], NULL);

			if (Dflag)
				disassemble(argv[i]);
		}

		free(d);
	}

	return 0;
}
