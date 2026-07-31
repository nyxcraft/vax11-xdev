/*
 * vax11-objread -- the structures on the disk, as they actually are.
 *
 * usage: vax11-objread [-h] [-S] [-s] [-r] [-p] [-A] [-a] file ...
 *          -h  file header      -S  sections / segments
 *          -s  symbol table     -r  relocation
 *          -p  program headers (ELF)   -A  archive headers
 *          -a  all of the above
 *
 * The distinction from vax11-objdump is raw against normalised, not ELF
 * against a.out.  objdump reports THROUGH vaxobj.h, which deliberately
 * flattens the two a.out flavours into one model so the other tools need not
 * care which they have.  That is the right default and it is exactly what you
 * cannot use when the model itself is what you doubt.
 *
 * So this prints the fields where they sit, with the values they hold: the
 * first four bytes of an a.out header rather than "the magic", both readings
 * of them when they are ambiguous, ELF's e_ident byte by byte, sh_link and
 * sh_info, st_other and st_shndx.  Everything the normalised view is entitled
 * to hide, this is obliged to show.
 */
#include <sys/stat.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vaxar.h"
#include "vaxobj.h"

static const char *Prog = "vax11-objread";
static int Hf, Sf, Symf, Rf, Pf, Af, Df;

static const char *
shtype(uint32_t t)
{
	static char b[16];

	switch (t) {
	case 0:  return "NULL";
	case 1:  return "PROGBITS";
	case 2:  return "SYMTAB";
	case 3:  return "STRTAB";
	case 4:  return "RELA";
	case 5:  return "HASH";
	case 6:  return "DYNAMIC";
	case 7:  return "NOTE";
	case 8:  return "NOBITS";
	case 9:  return "REL";
	case 11: return "DYNSYM";
	case 14: return "INIT_ARRAY";
	case 15: return "FINI_ARRAY";
	case 16: return "PREINIT_ARRAY";
	case 17: return "GROUP";
	case 18: return "SYMTAB_SHNDX";

	/* GNU extensions a VAX/NetBSD object carries -- every dynamic binary
	 * has .gnu.version (VERSYM) and .gnu.version_r (VERNEED), so a table
	 * that stopped at the base types printed "?" where readelf names them. */
	case 0x6ffffff6: return "GNU_HASH";
	case 0x6ffffffd: return "VERDEF";
	case 0x6ffffffe: return "VERNEED";
	case 0x6fffffff: return "VERSYM";
	}

	snprintf(b, sizeof b, "0x%x", t); /* unknown: the number, not a "?" */
	return b;
}

/* ELF file type, program-header type: named for the same reason as everything
 * else here -- "EXEC" and "GNU_EH_FRAME" say what "2" and "0x6474e550" do not. */
static const char *
etype(uint32_t t)
{
	switch (t) {
	case 0:  return "NONE";
	case 1:  return "REL";
	case 2:  return "EXEC";
	case 3:  return "DYN";
	case 4:  return "CORE";
	default: return "?";
	}
}

static const char *
ptype(uint32_t t)
{
	static char b[16];

	switch (t) {
	case 0: return "NULL";
	case 1: return "LOAD";
	case 2: return "DYNAMIC";
	case 3: return "INTERP";
	case 4: return "NOTE";
	case 5: return "SHLIB";
	case 6: return "PHDR";
	case 7: return "TLS";
	case 0x6474e550: return "GNU_EH_FRAME";
	case 0x6474e551: return "GNU_STACK";
	case 0x6474e552: return "GNU_RELRO";
	case 0x65041580: return "PAX_FLAGS";	/* NetBSD */
	}

	snprintf(b, sizeof b, "0x%x", t);
	return b;
}

/* Section flags in readelf's letters (Write/Alloc/eXec/Merge/Strings/...). */
static const char *
shflags(uint32_t f)
{
	static char b[12];
	int k = 0;

	if (f & 0x1)   b[k++] = 'W';
	if (f & 0x2)   b[k++] = 'A';
	if (f & 0x4)   b[k++] = 'X';
	if (f & 0x10)  b[k++] = 'M';
	if (f & 0x20)  b[k++] = 'S';
	if (f & 0x40)  b[k++] = 'I';
	if (f & 0x80)  b[k++] = 'L';
	if (f & 0x200) b[k++] = 'G';
	if (f & 0x400) b[k++] = 'T';
	b[k] = 0;
	return b;
}

/* Program-header flags R/W/X. */
static const char *
phflags(uint32_t f)
{
	static char b[4];
	int k = 0;

	if (f & 4) b[k++] = 'R';
	if (f & 2) b[k++] = 'W';
	if (f & 1) b[k++] = 'X';
	b[k] = 0;
	return b;
}

/* The DT_ tags a VAX/NetBSD object actually carries.  Named rather than
 * numbered because the whole point of this tool is to show what is there, and
 * "DT_NEEDED libc.so.12" says something that "1 -> 0x2f" does not. */
static const char *
dtag(uint32_t t)
{
	switch (t) {
	case 0:	 return "NULL";
	case 1:	 return "NEEDED";
	case 2:	 return "PLTRELSZ";
	case 3:	 return "PLTGOT";
	case 4:	 return "HASH";
	case 5:	 return "STRTAB";
	case 6:	 return "SYMTAB";
	case 7:	 return "RELA";
	case 8:	 return "RELASZ";
	case 9:	 return "RELAENT";
	case 10: return "STRSZ";
	case 11: return "SYMENT";
	case 12: return "INIT";
	case 13: return "FINI";
	case 14: return "SONAME";
	case 15: return "RPATH";
	case 16: return "SYMBOLIC";
	case 17: return "REL";
	case 18: return "RELSZ";
	case 19: return "RELENT";
	case 20: return "PLTREL";
	case 21: return "DEBUG";
	case 22: return "TEXTREL";
	case 23: return "JMPREL";
	case 24: return "BIND_NOW";
	case 25: return "INIT_ARRAY";
	case 26: return "FINI_ARRAY";
	case 27: return "INIT_ARRAYSZ";
	case 28: return "FINI_ARRAYSZ";
	case 30: return "FLAGS";

	/* The OS-specific range.  These are GNU extensions rather than base
	 * ELF, and a VAX/NetBSD libc carries them, so a reader that stops at
	 * the standard tags prints hex where every other tool prints a name. */
	case 0x6ffffff0: return "VERSYM";
	case 0x6ffffff9: return "RELACOUNT";
	case 0x6ffffffa: return "RELCOUNT";
	case 0x6ffffffb: return "FLAGS_1";
	case 0x6ffffffe: return "VERNEED";
	case 0x6fffffff: return "VERNEEDNUM";
	default: return NULL;
	}
}

/* A tag whose value is an index into DT_STRTAB rather than an address. */
static int
dtag_is_string(uint32_t t)
{
	return t == 1 || t == 14 || t == 15;
}

static const char *
elfsymtype(int info)
{
	switch (info & 0xf) {
	case 0:  return "NOTYPE";
	case 1:  return "OBJECT";
	case 2:  return "FUNC";
	case 3:  return "SECTION";
	case 4:  return "FILE";
	default: return "?";
	}
}

static const char *
elfbind(int info)
{
	switch ((info >> 4) & 0xf) {
	case 0:  return "LOCAL";
	case 1:  return "GLOBAL";
	case 2:  return "WEAK";
	default: return "?";
	}
}

static const char *
secname(const unsigned char *d, long n, const struct vo_exec *e, long idx)
{
	static char b[64];
	long ss, stroff, sh, k = 0;
	uint32_t nmo;

	b[0] = 0;

	if (e->shstrndx <= 0 || e->shstrndx >= e->shnum)
		return b;

	ss = e->shoff + e->shstrndx * e->shentsize;

	if (ss + VO_SHDRSZ > n)
		return b;

	stroff = (long)vo_le32(d + ss + 16);
	sh = e->shoff + idx * e->shentsize;

	if (sh + VO_SHDRSZ > n)
		return b;

	nmo = vo_le32(d + sh);

	while (stroff + (long)nmo + k < n && d[stroff + nmo + k]
	       && k < (long)sizeof b - 1)
		b[k] = (char)d[stroff + nmo + k], k++;

	b[k] = 0;
	return b;
}

static void
elf_dump(const unsigned char *d, long n, const struct vo_exec *e)
{
	long i;

	if (Hf) {
		printf("  e_ident   ");

		for (i = 0; i < 16; i++)
			printf("%02x ", d[i]);

		printf("\n            class %s  data %s  version %u  osabi %u\n",
		       d[4] == 1 ? "ELF32" : d[4] == 2 ? "ELF64" : "?",
		       d[5] == 1 ? "LSB" : d[5] == 2 ? "MSB" : "?", d[6], d[7]);
		printf("  e_type    %u  (%s)\n", vo_le16(d + 16),
		       etype(vo_le16(d + 16)));
		printf("  e_machine %u%s\n", e->machine,
		       e->machine == VO_EM_VAX ? "  (EM_VAX)" : "");
		printf("  e_version %u   e_flags 0x%x\n", vo_le32(d + 20),
		       vo_le32(d + 36));
		printf("  e_entry   0x%08x\n", e->entry);
		printf("  e_phoff   %ld   e_phnum %ld  e_phentsize %ld\n",
		       e->phoff, e->phnum, e->phentsize);
		printf("  e_shoff   %ld   e_shnum %ld  e_shentsize %ld\n",
		       e->shoff, e->shnum, e->shentsize);
		printf("  e_shstrndx %ld\n", e->shstrndx);
	}

	if (Pf && e->phoff) {
		printf("\nprogram headers:\n");
		printf("  %-3s %-13s %-10s %-10s %-10s %-8s %-8s %-4s %s\n", "n",
		       "type", "offset", "vaddr", "paddr", "filesz", "memsz",
		       "flg", "align");

		for (i = 0; i < e->phnum; i++) {
			long p = e->phoff + i * e->phentsize;

			if (p + VO_PHDRSZ > n)
				break;

			printf("  %-3ld %-13s 0x%08x 0x%08x 0x%08x %-8u %-8u %-4s %u\n",
			       i, ptype(vo_le32(d + p)), vo_le32(d + p + 4),
			       vo_le32(d + p + 8), vo_le32(d + p + 12),
			       vo_le32(d + p + 16), vo_le32(d + p + 20),
			       phflags(vo_le32(d + p + 24)), vo_le32(d + p + 28));
		}
	}

	if (Sf && e->shoff) {
		printf("\nsections:\n");
		printf("  %-3s %-18s %-13s %-4s %-10s %-8s %-8s %-3s %-4s %-4s %s\n",
		       "n", "name", "type", "flg", "addr", "offset", "size",
		       "es", "link", "info", "al");

		for (i = 0; i < e->shnum; i++) {
			long p = e->shoff + i * e->shentsize;

			if (p + VO_SHDRSZ > n)
				break;

			printf("  %-3ld %-18s %-13s %-4s 0x%08x %-8u %-8u %-3u %-4u %-4u %u\n",
			       i, secname(d, n, e, i), shtype(vo_le32(d + p + 4)),
			       shflags(vo_le32(d + p + 8)), vo_le32(d + p + 12),
			       vo_le32(d + p + 16), vo_le32(d + p + 20),
			       vo_le32(d + p + 36), vo_le32(d + p + 24),
			       vo_le32(d + p + 28), vo_le32(d + p + 32));
		}
	}

	if (Df) {
		long i2, dynoff = 0, dynsz = 0, strtab = 0;

		/* Find .dynamic through the SECTION table when there is one and
		 * through PT_DYNAMIC when there is not -- a stripped shared
		 * library keeps its program headers and loses its section
		 * headers, and the loader only ever reads the former. */
		for (i2 = 0; i2 < e->shnum; i2++) {
			long sh = e->shoff + i2 * e->shentsize;

			if (sh + VO_SHDRSZ > n)
				break;

			if (vo_le32(d + sh + 4) == 6) { /* SHT_DYNAMIC */
				dynoff = (long)vo_le32(d + sh + 16);
				dynsz = (long)vo_le32(d + sh + 20);
			}
		}

		if (!dynoff)
			for (i2 = 0; i2 < e->phnum; i2++) {
				long p = e->phoff + i2 * e->phentsize;

				if (p + VO_PHDRSZ > n)
					break;

				if (vo_le32(d + p) == 2) { /* PT_DYNAMIC */
					dynoff = (long)vo_le32(d + p + 4);
					dynsz = (long)vo_le32(d + p + 16);
				}
			}

		if (!dynoff) {
			printf("\nno dynamic section: this is a static object\n");
		}
		else {
			/* DT_STRTAB is an ADDRESS, and the strings have to be
			 * read from the file -- so it is mapped back through
			 * the PT_LOAD that contains it.  Assuming offset ==
			 * address works for most files and silently produces
			 * rubbish for the rest. */
			for (i2 = 0; i2 * 8 + 8 <= dynsz; i2++) {
				uint32_t tg = vo_le32(d + dynoff + i2 * 8);
				uint32_t vl = vo_le32(d + dynoff + i2 * 8 + 4);
				long k;

				if (tg != 5)
					continue;

				for (k = 0; k < e->phnum; k++) {
					long p = e->phoff + k * e->phentsize;
					uint32_t va, off, sz;

					if (p + VO_PHDRSZ > n)
						break;

					if (vo_le32(d + p) != 1)
						continue;

					off = vo_le32(d + p + 4);
					va = vo_le32(d + p + 8);
					sz = vo_le32(d + p + 16);

					if (vl >= va && vl < va + sz)
						strtab = (long)(off + (vl - va));
				}
			}

			printf("\ndynamic section (%ld entries at %ld):\n",
			       dynsz / 8, dynoff);

			for (i2 = 0; i2 * 8 + 8 <= dynsz; i2++) {
				uint32_t tg = vo_le32(d + dynoff + i2 * 8);
				uint32_t vl = vo_le32(d + dynoff + i2 * 8 + 4);
				const char *nm = dtag(tg);

				printf("  ");

				if (nm)
					printf("DT_%-12s ", nm);
				else
					printf("0x%-11x ", tg);

				if (dtag_is_string(tg) && strtab
				    && strtab + (long)vl < n)
					printf("%s\n", (const char *)d + strtab + vl);
				else
					printf("0x%08x\n", vl);

				if (!tg)
					break;
			}
		}
	}

	if (Symf && e->syms) {
		long ns = (long)e->syms / VO_ELFSYMSZ;

		printf("\nsymbols (%ld, from SHT_SYMTAB at %ld):\n", ns, e->symoff);
		printf("  %-4s %-10s %-8s %-7s %-6s %-6s %s\n", "n", "value",
		       "size", "type", "bind", "shndx", "name");

		for (i = 0; i < ns; i++) {
			long p = e->symoff + i * VO_ELFSYMSZ;
			struct vo_sym s;
			int info;

			if (p + VO_ELFSYMSZ > n)
				break;

			info = d[p + 12];
			vo_sym_at(d, n, e, i, &s);
			printf("  %-4ld 0x%08x %-8u %-7s %-6s %-6u %s\n", i,
			       vo_le32(d + p + 4), vo_le32(d + p + 8),
			       elfsymtype(info), elfbind(info),
			       vo_le16(d + p + 14), s.name);
		}
	}
}

static void
aout_dump(const unsigned char *d, long n, const struct vo_exec *e)
{
	long i, ns;

	if (Hf) {
		/* Both readings of the first four bytes, always.  Which one is
		 * right is the entire ambiguity between these two formats, and
		 * a tool that shows only its own answer cannot help you check
		 * it -- which is the reason this tool exists. */
		uint32_t mmag = 0;

		printf("  bytes 0-3 %02x %02x %02x %02x\n", d[0], d[1], d[2], d[3]);
		printf("            as a 4-byte magic: 0%o%s\n", vo_le32(d),
		       vo_badmag(vo_le32(d)) ? "  (not a magic)" : "");
		printf("            as 2-byte magic + a_stamp: 0%o, 0x%04x%s\n",
		       vo_le16(d), vo_le16(d + 2),
		       vo_badmag(vo_le16(d)) ? "  (not a magic)" : "");
		/* The third reading, when the first two fail: NetBSD/OpenBSD pack
		 * the machine id and flags into a big-endian first longword. */
		if (vo_midmag(vo_le32(d), &mmag, NULL))
			printf("            as MID-tagged midmag: MID_VAX (0x%x), magic 0%o\n",
			       VO_MID_VAX, mmag);
		printf("  read as   %s\n", vo_fmt_name(e->fmt));
		printf("  a_text    %-10u a_data  %u\n", e->text, e->data);
		printf("  a_bss     %-10u a_syms  %u\n", e->bss, e->syms);
		printf("  a_entry   0x%08x a_trsize %u  a_drsize %u\n", e->entry,
		       e->trsize, e->drsize);
		printf("  symbols divide by %d: %s\n",
		       e->fmt == VO_AOUT_BSD ? VO_NL_BSD : VO_NL_SYS3,
		       e->syms % (uint32_t)(e->fmt == VO_AOUT_BSD ? VO_NL_BSD
								  : VO_NL_SYS3)
			       ? "NO -- the format guess is wrong"
			       : "yes");
	}

	if (Sf) {
		printf("\nsegments (a.out has no section table; these are the\n"
		       "          header's own fields, laid out in file order):\n");
		printf("  %-9s %-9s %-9s\n", "name", "offset", "size");
		printf("  %-9s %-9ld %-9u\n", "text", e->txtoff, e->text);
		printf("  %-9s %-9ld %-9u\n", "data", e->txtoff + (long)e->text,
		       e->data);
		printf("  %-9s %-9ld %-9u\n", "text rel",
		       e->txtoff + (long)e->text + (long)e->data, e->trsize);
		printf("  %-9s %-9ld %-9u\n", "data rel",
		       e->txtoff + (long)e->text + (long)e->data + (long)e->trsize,
		       e->drsize);
		printf("  %-9s %-9ld %-9u\n", "symtab", e->symoff, e->syms);
		printf("  %-9s %-9ld %-9s\n", "strtab",
		       e->fmt == VO_AOUT_BSD ? e->stroff : 0,
		       e->fmt == VO_AOUT_BSD ? "" : "(none -- names are inline)");
	}

	if (Symf && e->syms) {
		int stride = (e->fmt == VO_AOUT_BSD) ? VO_NL_BSD : VO_NL_SYS3;

		ns = vo_nsyms(e);
		printf("\nsymbols (%ld, %d bytes each):\n", ns, stride);
		printf("  %-4s %-10s %-6s %-6s %-6s %s\n", "n", "value",
		       "n_type", "other", "desc",
		       e->fmt == VO_AOUT_BSD ? "n_strx -> name" : "name (inline)");

		for (i = 0; i < ns; i++) {
			struct vo_sym s;
			long p = e->symoff + i * stride;

			if (!vo_sym_at(d, n, e, i, &s))
				continue;

			printf("  %-4ld 0x%08x 0x%-4x %-6d %-6d ", i, s.value,
			       s.type, s.other, s.desc);

			if (e->fmt == VO_AOUT_BSD)
				printf("%u -> ", vo_le32(d + p));

			printf("%s\n", s.name);
		}
	}

	if (Rf && (e->trsize || e->drsize)) {
		long base = e->txtoff + (long)e->text + (long)e->data;
		int seg;

		for (seg = 0; seg < 2; seg++) {
			uint32_t sz = seg ? e->drsize : e->trsize;
			long off = seg ? base + (long)e->trsize : base;

			if (!sz)
				continue;

			printf("\n%s relocation (%u entries, %d bytes each):\n",
			       seg ? "data" : "text", sz / VO_RELSZ, VO_RELSZ);
			printf("  %-10s %-8s %-6s %-4s %-4s %s\n", "address",
			       "symbol", "pcrel", "len", "ext", "offset-bit");

			for (i = 0; i + VO_RELSZ <= (long)sz; i += VO_RELSZ) {
				struct vo_reloc r;

				if (off + i + VO_RELSZ > n)
					break;

				vo_reloc_at(d, off + i, &r);
				printf("  0x%08x %-8u %-6d %-4d %-4d %d\n",
				       r.address, r.symbolnum, r.pcrel,
				       1 << r.length, r.extern_, r.offset);
			}
		}
	}
}

static void
dump(const unsigned char *d, long n, const char *file, const char *member)
{
	struct vo_exec e;

	printf("\n%s%s%s%s:\n", file, member ? "(" : "", member ? member : "",
	       member ? ")" : "");

	if (!vo_detect(d, n, &e)) {
		printf("  not a VAX object (%ld bytes, starts %02x %02x %02x %02x)\n",
		       n, n > 0 ? d[0] : 0, n > 1 ? d[1] : 0, n > 2 ? d[2] : 0,
		       n > 3 ? d[3] : 0);
		return;
	}

	printf("  format    %s\n", vo_fmt_name(e.fmt));

	if (e.fmt == VO_ELF32) {
		elf_dump(d, n, &e);
		return;
	}

	/* -d on an a.out is not an error and not silence: the format has no
	 * dynamic linking at all, which is a fact worth stating once rather
	 * than leaving the reader to wonder whether the section was missed. */
	if (Df)
		printf("\n  a.out has no dynamic section: this is a static "
		       "object\n");

	aout_dump(d, n, &e);
}

int
main(int argc, char **argv)
{
	int i = 1;

	for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
		const char *o = argv[i] + 1;

		for (; *o; o++)
			switch (*o) {
			case 'h': Hf = 1; break;
			case 'S': Sf = 1; break;
			case 's': Symf = 1; break;
			case 'r': Rf = 1; break;
			case 'p': Pf = 1; break;
			case 'd': Df = 1; break;
			case 'A': Af = 1; break;
			case 'a': Hf = Sf = Symf = Rf = Pf = Af = Df = 1; break;
			default:
				fprintf(stderr,
					"usage: %s [-hSsrpdAa] file ...\n", Prog);
				return 2;
			}
	}

	if (i >= argc) {
		fprintf(stderr, "usage: %s [-hSsrpdAa] file ...\n", Prog);
		return 2;
	}

	if (!(Hf | Sf | Symf | Rf | Pf | Af | Df))
		Hf = 1;

	for (; i < argc; i++) {
		struct stat sb;
		FILE *f = fopen(argv[i], "rb");
		unsigned char *d;
		long n, p;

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
			printf("%s: archive\n", argv[i]);

			for (p = AR_SMAGIC;
			     p + AR_HDRSZ <= n
			     && !memcmp(d + p + ARH_FMAG, AR_FMAG, 2);) {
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

				if (Af)
					printf("  member %-18s %8ld bytes at %ld\n",
					       nm, size, p + AR_HDRSZ);

				if (strcmp(nm, AR_BSD_SYM) && strcmp(nm, "/")
				    && strcmp(nm, "//"))
					dump(d + p + AR_HDRSZ, size, argv[i], nm);

				p += AR_HDRSZ + AR_PAD(size);
			}
		}
		else
			dump(d, n, argv[i], NULL);

		free(d);
	}

	return 0;
}
