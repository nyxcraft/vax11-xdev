/*
 * vax11-strip -- remove the symbol table and relocation from a VAX object,
 * whichever personality wrote it, in place.
 *
 * usage: vax11-strip [-d] [-x] file ...
 *          -d  discard only the debugger entries, keep the symbols
 *          -x  discard local symbols, keep the globals (a.out only)
 *
 * For a.out, stripping is not truncation.  a_syms and the relocation sizes are
 * part of the header, and the text/data that follow are located by them; a
 * stripped file whose header still claims 400 bytes of symbols sends every
 * reader past the end.  So the header is rewritten as the bytes are dropped,
 * and the two a.out flavours differ in where those fields live -- System III
 * spends bytes 2..3 on a_stamp where BSD's magic is four bytes wide.  A 0413
 * object keeps its 1024-byte text offset: that is a load-time promise about
 * page alignment, not a consequence of what follows the header.
 *
 * For ELF, stripping means removing whole sections -- the static symbol table
 * (.symtab/.strtab) and the debug sections -- and rebuilding the section header
 * table around the gap; the loaded image, and so the program headers, are left
 * exactly where they were.  That code is shared with vax11-objcopy in
 * vaxelfstrip.h so the two agree.
 */
#include <sys/stat.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "vaxobj.h"
#include "vaxelfstrip.h"

static const char *Prog = "vax11-strip";
static int Dflag, Xflag;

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

/* Write `out' over `path' atomically, preserving the file's mode.  The temp is
 * a fresh unique file in the target's own directory (mkstemp = O_CREAT|O_EXCL),
 * so a local peer cannot pre-plant the name or a symlink for us to truncate.
 * Every output operation is checked: a short write or a close-time error must
 * never be renamed over the original as though it had succeeded. */
static void
write_inplace(const char *path, const unsigned char *out, long outn, int mode)
{
	char tmp[1200];
	int fd;
	FILE *o;

	if (snprintf(tmp, sizeof tmp, "%s.stripXXXXXX", path) >= (int)sizeof tmp)
		die("%s: name too long", path);
	fd = mkstemp(tmp);
	if (fd < 0)
		die("%s: %s", tmp, strerror(errno));
	o = fdopen(fd, "wb");
	if (!o) {
		close(fd);
		unlink(tmp);
		die("%s: %s", tmp, strerror(errno));
	}
	if (fwrite(out, 1, (size_t)outn, o) != (size_t)outn
	    || fflush(o) != 0 || fchmod(fd, mode & 07777) != 0
	    || fclose(o) != 0) {
		unlink(tmp);
		die("%s: %s", tmp, strerror(errno));
	}
	if (rename(tmp, path) != 0) {
		unlink(tmp);
		die("%s: %s", path, strerror(errno));
	}
}

/* Keep this symbol?  -d keeps everything but debugger entries; -x keeps only
 * globals; neither keeps anything when both are absent, which is the point. */
static int
keep(const struct vo_sym *s)
{
	if (!Dflag && !Xflag)
		return 0;

	if (s->type & VO_N_STAB)
		return 0; /* a debugger entry goes in every mode that strips */

	if (Xflag && !(s->type & VO_N_EXT))
		return 0;

	return 1;
}

static void
strip_one(const char *path)
{
	struct stat sb;
	FILE *f;
	unsigned char *d, *out;
	struct vo_exec e;
	long n, i, ns, keptn = 0, outn;
	unsigned char *syms = NULL;
	char *strs = NULL;
	long symn = 0, strn = 0;

	if (stat(path, &sb) != 0 || !(f = fopen(path, "rb")))
		die("%s: %s", path, strerror(errno));

	n = (long)sb.st_size;
	d = malloc((size_t)(n ? n : 1));

	if (!d || fread(d, 1, (size_t)n, f) != (size_t)n)
		die("%s: read failed", path);

	fclose(f);

	if (!vo_detect(d, n, &e)) {
		fprintf(stderr, "%s: %s: not a VAX object\n", Prog, path);
		free(d);
		return;
	}

	/* ELF is edited by removing whole sections, not by rewriting an a.out
	 * header.  The default drops the symbol table and any debug sections;
	 * -d drops only the debug sections (keeping .symtab).  -x -- keep the
	 * globals -- would mean rebuilding .symtab, which is not done here. */
	if (e.fmt == VO_ELF32) {
		unsigned char *eo;
		long eon;
		int r;

		if (Xflag) {
			fprintf(stderr, "%s: %s: -x is not supported for ELF; "
				"use plain strip (all symbols) or -d (debug "
				"only)\n", Prog, path);
			free(d);
			return;
		}

		r = ves_strip(d, n, &e, Dflag ? VES_DEBUG : (VES_SYMBOLS | VES_DEBUG),
			      &eo, &eon);

		if (r < 0)
			fprintf(stderr, "%s: %s: cannot strip this ELF\n", Prog,
				path);
		else if (r > 0) {
			write_inplace(path, eo, eon, (int)(sb.st_mode & 07777));
			free(eo);
		}
		/* r == 0: nothing to remove; leave the file and its mtime alone */

		free(d);
		return;
	}

	if (!e.syms && !e.trsize && !e.drsize) {
		free(d); /* already stripped: leave the file's mtime alone */
		return;
	}

	ns = vo_nsyms(&e);

	if (Dflag || Xflag) {
		int stride = (e.fmt == VO_AOUT_BSD) ? VO_NL_BSD : VO_NL_SYS3;

		syms = malloc((size_t)(e.syms ? e.syms : 1));
		strs = malloc((size_t)n + 4);

		if (!syms || !strs)
			die("out of memory");

		/* A BSD string table's first longword is its own length, so the
		 * first name starts at 4 -- and offset 0 must stay unused,
		 * because a symbol with strx 0 means "no name". */
		ple32((unsigned char *)strs, 0); /* patched at the end */
		strn = 4;

		for (i = 0; i < ns; i++) {
			struct vo_sym s;
			unsigned char *src = d + e.symoff + i * stride;

			if (!vo_sym_at(d, n, &e, i, &s) || !keep(&s))
				continue;

			memcpy(syms + symn, src, (size_t)stride);

			/* A BSD entry points into a string table that is being
			 * rebuilt, so its index has to be rewritten; a System
			 * III entry carries the name and needs nothing. */
			if (e.fmt == VO_AOUT_BSD) {
				size_t l = strlen(s.name) + 1;

				ple32(syms + symn, (uint32_t)strn);
				memcpy(strs + strn, s.name, l);
				strn += (long)l;
			}

			symn += stride;
			keptn++;
		}

		if (e.fmt == VO_AOUT_BSD)
			ple32((unsigned char *)strs, (uint32_t)strn);
		else
			strn = 0;
	}

	/* text and data survive; relocation never does -- a stripped object is
	 * not relinkable, which is what strip means. */
	outn = e.txtoff + (long)e.text + (long)e.data + symn + strn;
	out = malloc((size_t)outn);

	if (!out)
		die("out of memory");

	memcpy(out, d, (size_t)(e.txtoff + (long)e.text + (long)e.data));

	if (symn)
		memcpy(out + e.txtoff + e.text + e.data, syms, (size_t)symn);

	if (strn)
		memcpy(out + e.txtoff + e.text + e.data + symn, strs, (size_t)strn);

	/* Rewrite the header.  Same offsets in both flavours for everything but
	 * the magic, which is why only a_syms/a_trsize/a_drsize move here. */
	ple32(out + 16, (uint32_t)symn);
	ple32(out + 24, 0);
	ple32(out + 28, 0);

	write_inplace(path, out, outn, (int)(sb.st_mode & 07777));

	free(out);
	free(syms);
	free(strs);
	free(d);
}

int
main(int argc, char **argv)
{
	int i = 1;

	for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
		const char *o = argv[i] + 1;

		for (; *o; o++)
			switch (*o) {
			case 'd': Dflag = 1; break;
			case 'x': Xflag = 1; break;
			default:
				fprintf(stderr, "usage: %s [-d] [-x] file ...\n",
					Prog);
				return 2;
			}
	}

	if (i >= argc) {
		fprintf(stderr, "usage: %s [-d] [-x] file ...\n", Prog);
		return 2;
	}

	for (; i < argc; i++)
		strip_one(argv[i]);

	return 0;
}
