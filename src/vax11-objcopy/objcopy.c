/*
 * vax11-objcopy -- copy a VAX object, optionally into the other personality.
 *
 * usage: vax11-objcopy [-O FORMAT] [-S] [-g] [-j SEG] in [out]
 *          -O a.out-bsd | a.out-sys3 | elf32-vax | binary
 *          -S  drop the symbol table and relocation (ELF: .symtab + debug)
 *          -g  drop only the debugger entries (ELF: the debug sections)
 *          -j text | data     write just that segment, raw
 *
 * For an ELF input, -S and -g remove whole sections rather than rewriting an
 * a.out header (the same code vax11-strip uses, vaxelfstrip.h), and -O binary
 * writes the loadable image -- the ELF analogue of the a.out text+data extract.
 *
 * The interesting operation is -O between the two a.out flavours, because they
 * disagree about the two things an object is mostly made of:
 *
 *   header   BSD's magic is a 4-byte int; System III's is a 2-byte short with
 *            a_stamp behind it.  Same 32 bytes, different meaning.
 *   symbols  BSD is 12 bytes with an index into a string table; System III is
 *            16 with the name inside, and no string table at all.
 *
 * Converting toward System III therefore TRUNCATES names to eight characters,
 * and truncation can collide: two symbols that differ only after the eighth
 * character become one name with two values, which a later link resolves
 * silently and wrongly.  That is reported, not swallowed -- it is the one thing
 * about this conversion a caller cannot discover afterwards.
 */
#include <sys/stat.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "vaxobj.h"
#include "vaxelfw.h"
#include "vaxelfstrip.h"

static const char *Prog = "vax11-objcopy";
static int Sflag, Gflag;
static const char *Ofmt, *Jseg;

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

static void
ple16(unsigned char *p, uint32_t v)
{
	p[0] = (unsigned char)v;
	p[1] = (unsigned char)(v >> 8);
}

static int
keep(const struct vo_sym *s)
{
	if (Sflag)
		return 0;

	if (Gflag && (s->type & VO_N_STAB))
		return 0;

	return 1;
}

int
main(int argc, char **argv)
{
	struct stat sb;
	FILE *f;
	unsigned char *d, *out;
	struct vo_exec e;
	enum vo_fmt to;
	long n, i, ns, symn = 0, strn = 0, outn, hdr;
	unsigned char *syms;
	char *strs;
	const char *in, *dst;
	int nkept = 0, ncollide = 0, argi = 1;

	for (; argi < argc && argv[argi][0] == '-' && argv[argi][1]; argi++) {
		if (!strcmp(argv[argi], "-O") && argi + 1 < argc)
			Ofmt = argv[++argi];
		else if (!strcmp(argv[argi], "-j") && argi + 1 < argc)
			Jseg = argv[++argi];
		else if (!strcmp(argv[argi], "-S"))
			Sflag = 1;
		else if (!strcmp(argv[argi], "-g"))
			Gflag = 1;
		else {
			fprintf(stderr,
				"usage: %s [-O a.out-bsd|a.out-sys3|binary] "
				"[-S] [-g] [-j text|data] in [out]\n", Prog);
			return 2;
		}
	}

	if (argi >= argc) {
		fprintf(stderr, "usage: %s [-O FORMAT] [-S] [-g] [-j SEG] in [out]\n",
			Prog);
		return 2;
	}

	in = argv[argi++];
	dst = (argi < argc) ? argv[argi] : in;

	if (stat(in, &sb) != 0 || !(f = fopen(in, "rb")))
		die("%s: %s", in, strerror(errno));

	n = (long)sb.st_size;
	d = malloc((size_t)(n ? n : 1));

	if (!d || fread(d, 1, (size_t)n, f) != (size_t)n)
		die("%s: read failed", in);

	fclose(f);

	if (!vo_detect(d, n, &e))
		die("%s: not a VAX object", in);

	/* ELF input is edited by removing whole sections: -S drops the symbol
	 * table and the debug sections, -g drops only the debug sections.  The
	 * a.out-shaped conversions below (-O, -j) do not apply to it.  The
	 * removal is shared with vax11-strip in vaxelfstrip.h. */
	if (e.fmt == VO_ELF32) {
		unsigned char *eo = d;
		long eon = n;
		int allocd = 0;
		char tmp[1200];
		FILE *o;

		/* -O binary: the loadable image, each PT_LOAD placed at its
		 * virtual address with the gaps between them zero -- the ELF
		 * analogue of a.out's text+data extract. */
		if (Ofmt && !strcmp(Ofmt, "binary")) {
			/* 64-bit so an attacker's p_vaddr+p_filesz cannot wrap the
			 * span: a segment whose 32-bit va+fz wrapped would leave `hi'
			 * short of it, and the memcpy below would then write past the
			 * allocated image. */
			uint64_t lo = 0xffffffffu, hi = 0;
			unsigned char *img;
			long k;
			FILE *o;

			for (k = 0; k < e.phnum; k++) {
				long p = e.phoff + k * e.phentsize;

				if (p + VO_PHDRSZ > n || vo_le32(d + p) != 1)
					continue; /* PT_LOAD only */

				uint64_t va = vo_le32(d + p + 8);
				uint64_t fz = vo_le32(d + p + 16);

				if (va < lo)
					lo = va;
				if (va + fz > hi)
					hi = va + fz;
			}

			if (hi <= lo)
				die("%s: no loadable segments to extract", in);

			if (!(img = calloc(1, (size_t)(hi - lo))))
				die("out of memory");

			for (k = 0; k < e.phnum; k++) {
				long p = e.phoff + k * e.phentsize;

				if (p + VO_PHDRSZ > n || vo_le32(d + p) != 1)
					continue;

				uint64_t va = vo_le32(d + p + 8);
				uint32_t off = vo_le32(d + p + 4);
				uint32_t fz = vo_le32(d + p + 16);

				/* Bound BOTH ends: source within the file, and dest
				 * within the allocated [lo,hi) image. */
				if ((long)off + fz <= n && va >= lo
				    && (va - lo) + fz <= (hi - lo))
					memcpy(img + (va - lo), d + off, fz);
			}

			if (!(o = fopen(dst, "wb")))
				die("%s: %s", dst, strerror(errno));

			fwrite(img, 1, (size_t)(hi - lo), o);
			fclose(o);
			free(img);
			free(d);
			return 0;
		}

		if (Ofmt || Jseg)
			die("%s: ELF input: only -S, -g and -O binary are "
			    "supported", in);

		if (Sflag || Gflag) {
			int r = ves_strip(d, n, &e,
					  Sflag ? (VES_SYMBOLS | VES_DEBUG)
						: VES_DEBUG, &eo, &eon);

			if (r < 0)
				die("%s: cannot strip this ELF", in);

			if (r == 0)
				eo = d, eon = n; /* nothing to remove: copy through */
			else
				allocd = 1;
		}

		{
			/* fresh unique file in dst's dir (O_CREAT|O_EXCL), no
			 * planted name/symlink truncated; every op checked */
			int fd;

			if (snprintf(tmp, sizeof tmp, "%s.objcopyXXXXXX", dst)
			    >= (int)sizeof tmp)
				die("%s: name too long", dst);
			if ((fd = mkstemp(tmp)) < 0)
				die("%s: %s", tmp, strerror(errno));
			if (!(o = fdopen(fd, "wb"))) {
				close(fd); unlink(tmp);
				die("%s: %s", tmp, strerror(errno));
			}
			if (fwrite(eo, 1, (size_t)eon, o) != (size_t)eon
			    || fflush(o) != 0
			    || fchmod(fd, sb.st_mode & 07777) != 0
			    || fclose(o) != 0) {
				unlink(tmp);
				die("%s: %s", tmp, strerror(errno));
			}
			if (rename(tmp, dst) != 0) {
				unlink(tmp);
				die("%s: %s", dst, strerror(errno));
			}
		}

		if (allocd)
			free(eo);

		free(d);
		return 0;
	}

	/* -j and -O binary both mean "just the bytes", which needs no header at
	 * all and so short-circuits everything below. */
	if (Jseg || (Ofmt && !strcmp(Ofmt, "binary"))) {
		long off = e.txtoff, len = (long)e.text + (long)e.data;
		FILE *o;

		if (Jseg && !strcmp(Jseg, "data")) {
			off = e.txtoff + (long)e.text;
			len = (long)e.data;
		}
		else if (Jseg && !strcmp(Jseg, "text"))
			len = (long)e.text;
		else if (Jseg)
			die("-j: want text or data");

		o = fopen(dst, "wb");

		if (!o)
			die("%s: %s", dst, strerror(errno));

		fwrite(d + off, 1, (size_t)len, o);
		fclose(o);
		return 0;
	}

	to = e.fmt;

	if (Ofmt && !strcmp(Ofmt, "elf32-vax")) {
		if (vax_write_elf(d, n, &e, dst, &sb) != 0)
			die("%s: %s", dst, strerror(errno));

		return 0;
	}

	if (Ofmt) {
		if (!strcmp(Ofmt, "a.out-bsd"))
			to = VO_AOUT_BSD;
		else if (!strcmp(Ofmt, "a.out-sys3"))
			to = VO_AOUT_SYS3;
		else
			die("-O: want a.out-bsd, a.out-sys3, elf32-vax "
			    "or binary");
	}

	ns = vo_nsyms(&e);
	syms = malloc((size_t)(ns ? ns * VO_NL_SYS3 : 1));
	strs = malloc((size_t)n + 4);

	if (!syms || !strs)
		die("out of memory");

	ple32((unsigned char *)strs, 0);
	strn = 4;

	for (i = 0; i < ns; i++) {
		struct vo_sym s;
		unsigned char *q;

		if (!vo_sym_at(d, n, &e, i, &s) || !keep(&s))
			continue;

		q = syms + symn;

		if (to == VO_AOUT_SYS3) {
			size_t l = strlen(s.name);
			long k;

			memset(q, 0, VO_NL_SYS3);
			memcpy(q, s.name, l > VO_S3_NAMSZ ? VO_S3_NAMSZ : l);

			/* Truncation is lossy and can collide.  Say so: a
			 * caller cannot recover the original name afterwards,
			 * and two symbols sharing eight characters become one
			 * that a later link resolves silently and wrongly. */
			if (l > VO_S3_NAMSZ) {
				for (k = 0; k < symn; k += VO_NL_SYS3)
					if (!memcmp(syms + k, q, VO_S3_NAMSZ)) {
						fprintf(stderr,
							"%s: %s: `%s' collides "
							"with an earlier symbol "
							"at eight characters\n",
							Prog, in, s.name);
						ncollide++;
						break;
					}

				if (k >= symn)
					fprintf(stderr,
						"%s: %s: `%s' truncated to `%.8s'\n",
						Prog, in, s.name, s.name);
			}

			q[8] = (unsigned char)s.type;
			q[9] = (unsigned char)s.other;
			ple16(q + 10, (uint32_t)s.desc);
			ple32(q + 12, s.value);
			symn += VO_NL_SYS3;
		}
		else {
			size_t l = strlen(s.name) + 1;

			ple32(q, (uint32_t)strn);
			q[4] = (unsigned char)s.type;
			q[5] = (unsigned char)s.other;
			ple16(q + 6, (uint32_t)s.desc);
			ple32(q + 8, s.value);
			memcpy(strs + strn, s.name, l);
			strn += (long)l;
			symn += VO_NL_BSD;
		}

		nkept++;
	}

	if (to == VO_AOUT_SYS3)
		strn = 0;
	else
		ple32((unsigned char *)strs, (uint32_t)strn);

	/* Relocation survives a format change unaltered -- it is the one part
	 * both flavours lay out identically -- but not -S, which is what makes
	 * a stripped object unlinkable. */
	{
		long rel = Sflag ? 0 : (long)e.trsize + (long)e.drsize;
		long relsrc = e.txtoff + (long)e.text + (long)e.data;

		hdr = e.txtoff;
		outn = hdr + (long)e.text + (long)e.data + rel + symn + strn;
		out = calloc(1, (size_t)outn);

		if (!out)
			die("out of memory");

		memcpy(out, d, (size_t)hdr);
		memcpy(out + hdr, d + e.txtoff, (size_t)(e.text + e.data));

		if (rel)
			memcpy(out + hdr + e.text + e.data, d + relsrc, (size_t)rel);

		if (symn)
			memcpy(out + hdr + e.text + e.data + rel, syms, (size_t)symn);

		if (strn)
			memcpy(out + hdr + e.text + e.data + rel + symn, strs,
			       (size_t)strn);

		/* The header last, because the magic's WIDTH is what changes.
		 * Writing a 4-byte BSD magic over a System III header would
		 * clear a_stamp; writing a 2-byte one over a BSD header would
		 * leave the old top half in place. */
		if (to == VO_AOUT_SYS3) {
			ple16(out, e.magic);
			ple16(out + 2, e.stamp ? e.stamp : 0);
		}
		else
			ple32(out, e.magic);

		ple32(out + 16, (uint32_t)symn);
		ple32(out + 24, Sflag ? 0 : e.trsize);
		ple32(out + 28, Sflag ? 0 : e.drsize);
	}

	{
		char tmp[1200];
		FILE *o;
		int fd;

		if (snprintf(tmp, sizeof tmp, "%s.objcopyXXXXXX", dst) >= (int)sizeof tmp)
			die("%s: name too long", dst);
		if ((fd = mkstemp(tmp)) < 0)		/* O_CREAT|O_EXCL: no symlink */
			die("%s: %s", tmp, strerror(errno));
		if (!(o = fdopen(fd, "wb"))) {
			close(fd); unlink(tmp);
			die("%s: %s", tmp, strerror(errno));
		}
		if (fwrite(out, 1, (size_t)outn, o) != (size_t)outn
		    || fflush(o) != 0 || fchmod(fd, sb.st_mode & 07777) != 0
		    || fclose(o) != 0) {
			unlink(tmp);
			die("%s: %s", tmp, strerror(errno));
		}
		if (rename(tmp, dst) != 0) {
			unlink(tmp);
			die("%s: %s", dst, strerror(errno));
		}
	}

	if (ncollide)
		fprintf(stderr, "%s: %s: %d name collision%s after truncation\n",
			Prog, in, ncollide, ncollide == 1 ? "" : "s");

	free(out);
	free(syms);
	free(strs);
	free(d);
	return ncollide ? 1 : 0;
}
