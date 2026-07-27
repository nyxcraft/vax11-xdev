/*
 * vax11-objcopy -- copy a VAX object, optionally into the other personality.
 *
 * usage: vax11-objcopy [-O FORMAT] [-S] [-g] [-j SEG] in [out]
 *          -O a.out-bsd | a.out-sys3 | binary
 *          -S  drop the symbol table and relocation
 *          -g  drop only the debugger entries
 *          -j text | data     write just that segment, raw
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

#include "vaxobj.h"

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

/* ---------------------------------------------------------- a.out -> ELF
 *
 * A relocatable a.out becomes an ET_REL ELF32 for VAX: .text, .data, .bss, the
 * symbol and string tables, and .rela sections for the relocation.
 *
 * The addends are the part that needs thought rather than copying.  a.out is a
 * REL format -- the addend lives in the bytes -- and ELF/VAX is RELA, with the
 * addend in the record.  For an absolute reference that is a straight move.
 * For a PC-relative one it is not:
 *
 *     a.out   the assembler stored A = -(r_address + size), so the field is
 *             correct for a segment loaded at zero, and the linker computes
 *             S + A - base.
 *     ELF     R_VAX_PC32 is S + A - P, where P is the ADDRESS of the field,
 *             which is base + r_offset.
 *
 * Setting them equal gives A_elf = A_aout + r_offset.  Copying the addend
 * across unchanged leaves every pc-relative reference wrong by its own offset
 * in the section -- small, plausible, and fatal.
 */
#define R_VAX_32   1
#define R_VAX_16   2
#define R_VAX_8    3
#define R_VAX_PC32 4
#define R_VAX_PC16 5
#define R_VAX_PC8  6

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

/* Build the ELF.  Section order is fixed so the indices below are known:
 * 0 null, 1 .text, 2 .data, 3 .bss, 4 .rela.text, 5 .rela.data,
 * 6 .symtab, 7 .strtab, 8 .shstrtab. */
static void
write_elf(const unsigned char *d, long n, const struct vo_exec *e,
	  const char *dst, struct stat *sb)
{
	static const char shstr[] =
		"\0.text\0.data\0.bss\0.rela.text\0.rela.data\0.symtab\0.strtab"
		"\0.shstrtab";
	static const int shnm[] = { 0, 1, 7, 13, 18, 29, 40, 48, 56 };
	unsigned char eh[VO_EHDRSZ], *sh, *syms, *rel;
	char *strs;
	long ns = vo_nsyms(e), i, nsym = 0, strn = 1, nrel = 0, ntrel = 0;
	long off, symoff, stroff, shoff, reloff;
	int *map;
	FILE *o;

	map = calloc((size_t)(ns ? ns : 1), sizeof *map);
	syms = calloc((size_t)(ns + 5), VO_ELFSYMSZ);
	strs = calloc((size_t)n + 64, 1);
	rel = calloc((size_t)((e->trsize + e->drsize) / VO_RELSZ + 1), 12);

	if (!map || !syms || !strs || !rel)
		die("out of memory");

	/* index 0 is the null symbol; 1..3 name the sections, which is what a
	 * segment-relative relocation refers to */
	nsym = 4;

	for (i = 1; i <= 3; i++) {
		unsigned char *q = syms + i * VO_ELFSYMSZ;

		q[12] = 3 << 0; /* STT_SECTION, STB_LOCAL */
		ple16(q + 14, (uint32_t)i);
	}

	for (i = 0; i < ns; i++) {
		struct vo_sym s;
		unsigned char *q;
		int ty;

		map[i] = 0;

		if (!vo_sym_at(d, n, e, i, &s) || !s.name[0]
		    || (s.type & VO_N_STAB))
			continue;

		q = syms + nsym * VO_ELFSYMSZ;
		ple32(q, (uint32_t)strn);
		ty = s.type & VO_N_TYPE;

		/* An a.out symbol's value is an ADDRESS in the a.out image --
		 * data sits after text, bss after that -- while ELF st_value is
		 * an offset WITHIN ITS SECTION.  Copying it across unchanged
		 * leaves every data symbol too high by the text size, which a
		 * later link resolves to a plausible address inside the wrong
		 * section. */
		ple32(q + 4,
		      ty == VO_N_DATA  ? s.value - e->text
		      : ty == VO_N_BSS ? s.value - e->text - e->data
				       : s.value);
		ple16(q + 14,
		      ty == VO_N_TEXT   ? 1
		      : ty == VO_N_DATA ? 2
		      : ty == VO_N_BSS	? 3
		      : ty == VO_N_ABS	? (uint32_t)VO_SHN_ABS
					: (uint32_t)VO_SHN_UNDEF);
		q[12] = (unsigned char)((s.type & VO_N_EXT) ? (1 << 4) : 0);
		strcpy(strs + strn, s.name);
		strn += (long)strlen(s.name) + 1;
		map[i] = (int)nsym++;
	}

	/* relocation, text then data, with the addend converted */
	for (i = 0; i < 2; i++) {
		long rb = e->txtoff + (long)e->text + (long)e->data
			  + (i ? (long)e->trsize : 0);
		uint32_t rs = i ? e->drsize : e->trsize, j;

		for (j = 0; j + VO_RELSZ <= rs; j += VO_RELSZ) {
			struct vo_reloc r;
			unsigned char *q = rel + nrel * 12;
			long addend;
			int nb, ty, sym;

			vo_reloc_at(d, rb + j, &r);
			nb = 1 << r.length;
			addend = (nb == 4)   ? (int32_t)vo_le32(d + e->txtoff
						+ (i ? e->text : 0) + r.address)
				 : (nb == 2) ? (int16_t)vo_le16(d + e->txtoff
						+ (i ? e->text : 0) + r.address)
					     : (int8_t)d[e->txtoff
						+ (i ? e->text : 0) + r.address];

			/* the conversion: see the note above */
			if (r.pcrel)
				addend += (long)r.address;

			ty = r.pcrel ? (nb == 4 ? R_VAX_PC32
				        : nb == 2 ? R_VAX_PC16 : R_VAX_PC8)
				     : (nb == 4 ? R_VAX_32
				        : nb == 2 ? R_VAX_16 : R_VAX_8);

			if (r.extern_)
				sym = (r.symbolnum < (uint32_t)ns)
					      ? map[r.symbolnum]
					      : 0;
			else
				sym = (r.symbolnum == VO_N_TEXT)   ? 1
				      : (r.symbolnum == VO_N_DATA) ? 2
								   : 3;

			ple32(q, r.address);
			ple32(q + 4, ((uint32_t)sym << 8) | (uint32_t)ty);
			ple32(q + 8, (uint32_t)addend);
			nrel++;

			if (!i)
				ntrel++;
		}
	}

	/* lay the file out */
	off = VO_EHDRSZ;
	reloff = off + (long)e->text + (long)e->data;
	symoff = reloff + nrel * 12;
	stroff = symoff + nsym * VO_ELFSYMSZ;
	shoff = stroff + strn + (long)sizeof shstr;

	memset(eh, 0, sizeof eh);
	eh[0] = 0x7f;
	memcpy(eh + 1, "ELF", 3);
	eh[4] = 1;  /* ELFCLASS32 */
	eh[5] = 1;  /* ELFDATA2LSB */
	eh[6] = 1;  /* EV_CURRENT */
	ple16(eh + 16, 1);		 /* ET_REL */
	ple16(eh + 18, VO_EM_VAX);
	ple32(eh + 20, 1);
	ple32(eh + 32, (uint32_t)shoff);
	ple16(eh + 40, VO_EHDRSZ);
	ple16(eh + 46, VO_SHDRSZ);
	ple16(eh + 48, 9);
	ple16(eh + 50, 8);

	sh = calloc(9, VO_SHDRSZ);

	if (!sh)
		die("out of memory");

	{
		struct { int nm, ty, fl, off, sz, lnk, inf, ent; } S[9] = {
			{ 0, 0, 0, 0, 0, 0, 0, 0 },
			{ 0, 1, 0x6, (int)off, (int)e->text, 0, 0, 0 },
			{ 1, 1, 0x3, (int)(off + e->text), (int)e->data, 0, 0, 0 },
			{ 2, 8, 0x3, (int)(off + e->text + e->data), (int)e->bss,
			  0, 0, 0 },
			{ 3, 4, 0, (int)reloff, (int)(ntrel * 12), 6, 1, 12 },
			{ 4, 4, 0, (int)(reloff + ntrel * 12),
			  (int)((nrel - ntrel) * 12), 6, 2, 12 },
			{ 5, 2, 0, (int)symoff, (int)(nsym * VO_ELFSYMSZ), 7, 4,
			  (int)VO_ELFSYMSZ },
			{ 6, 3, 0, (int)stroff, (int)strn, 0, 0, 0 },
			{ 7, 3, 0, (int)(stroff + strn), (int)sizeof shstr, 0, 0, 0 }
		};
		int k;

		for (k = 0; k < 9; k++) {
			unsigned char *q = sh + k * VO_SHDRSZ;

			ple32(q, (uint32_t)shnm[S[k].nm + (k ? 1 : 0) - (k ? 1 : 0)]);
			ple32(q, (uint32_t)shnm[k]);
			ple32(q + 4, (uint32_t)S[k].ty);
			ple32(q + 8, (uint32_t)S[k].fl);
			ple32(q + 16, (uint32_t)S[k].off);
			ple32(q + 20, (uint32_t)S[k].sz);
			ple32(q + 24, (uint32_t)S[k].lnk);
			ple32(q + 28, (uint32_t)S[k].inf);
			ple32(q + 32, 4);
			ple32(q + 36, (uint32_t)S[k].ent);
		}
	}

	o = fopen(dst, "wb");

	if (!o)
		die("%s: %s", dst, strerror(errno));

	fwrite(eh, 1, sizeof eh, o);
	fwrite(d + e->txtoff, 1, (size_t)(e->text + e->data), o);
	fwrite(rel, 1, (size_t)(nrel * 12), o);
	fwrite(syms, 1, (size_t)(nsym * VO_ELFSYMSZ), o);
	fwrite(strs, 1, (size_t)strn, o);
	fwrite(shstr, 1, sizeof shstr, o);
	fwrite(sh, 1, 9 * VO_SHDRSZ, o);
	fclose(o);
	chmod(dst, sb->st_mode & 07777);
	free(map);
	free(syms);
	free(strs);
	free(rel);
	free(sh);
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

	if (e.fmt == VO_ELF32)
		die("%s: ELF32 -- not handled yet", in);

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
		write_elf(d, n, &e, dst, &sb);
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

		snprintf(tmp, sizeof tmp, "%s.objcopy.tmp", dst);
		o = fopen(tmp, "wb");

		if (!o)
			die("%s: %s", tmp, strerror(errno));

		fwrite(out, 1, (size_t)outn, o);
		fclose(o);
		chmod(tmp, sb.st_mode & 07777);

		if (rename(tmp, dst) != 0)
			die("%s: %s", dst, strerror(errno));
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
