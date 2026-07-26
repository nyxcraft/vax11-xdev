/*
 * vax11-readobj -- the structures on the disk, as they actually are.
 *
 * usage: vax11-readobj [-h] [-S] [-s] [-r] [-p] [-A] [-a] file ...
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

static const char *Prog = "vax11-readobj";
static int Hf, Sf, Symf, Rf, Pf, Af;

static const char *
shtype(uint32_t t)
{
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
	default: return "?";
	}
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
		printf("  e_type    %u\n", vo_le16(d + 16));
		printf("  e_machine %u%s\n", e->machine,
		       e->machine == VO_EM_VAX ? "  (EM_VAX)" : "");
		printf("  e_entry   0x%08x\n", e->entry);
		printf("  e_phoff   %ld   e_phnum %ld  e_phentsize %ld\n",
		       e->phoff, e->phnum, e->phentsize);
		printf("  e_shoff   %ld   e_shnum %ld  e_shentsize %ld\n",
		       e->shoff, e->shnum, e->shentsize);
		printf("  e_shstrndx %ld\n", e->shstrndx);
	}

	if (Pf && e->phoff) {
		printf("\nprogram headers:\n");
		printf("  %-3s %-8s %-10s %-10s %-8s %-8s %-5s\n", "n", "type",
		       "offset", "vaddr", "filesz", "memsz", "flags");

		for (i = 0; i < e->phnum; i++) {
			long p = e->phoff + i * e->phentsize;

			if (p + VO_PHDRSZ > n)
				break;

			printf("  %-3ld %-8u 0x%08x 0x%08x %-8u %-8u %u\n", i,
			       vo_le32(d + p), vo_le32(d + p + 4),
			       vo_le32(d + p + 8), vo_le32(d + p + 16),
			       vo_le32(d + p + 20), vo_le32(d + p + 24));
		}
	}

	if (Sf && e->shoff) {
		printf("\nsections:\n");
		printf("  %-3s %-18s %-9s %-10s %-9s %-8s %-4s %-4s\n", "n",
		       "name", "type", "addr", "offset", "size", "link", "info");

		for (i = 0; i < e->shnum; i++) {
			long p = e->shoff + i * e->shentsize;

			if (p + VO_SHDRSZ > n)
				break;

			printf("  %-3ld %-18s %-9s 0x%08x %-9u %-8u %-4u %-4u\n",
			       i, secname(d, n, e, i), shtype(vo_le32(d + p + 4)),
			       vo_le32(d + p + 12), vo_le32(d + p + 16),
			       vo_le32(d + p + 20), vo_le32(d + p + 24),
			       vo_le32(d + p + 28));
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
		printf("  bytes 0-3 %02x %02x %02x %02x\n", d[0], d[1], d[2], d[3]);
		printf("            as a 4-byte magic: 0%o%s\n", vo_le32(d),
		       vo_badmag(vo_le32(d)) ? "  (not a magic)" : "");
		printf("            as 2-byte magic + a_stamp: 0%o, 0x%04x%s\n",
		       vo_le16(d), vo_le16(d + 2),
		       vo_badmag(vo_le16(d)) ? "  (not a magic)" : "");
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

	if (e.fmt == VO_ELF32)
		elf_dump(d, n, &e);
	else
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
			case 'A': Af = 1; break;
			case 'a': Hf = Sf = Symf = Rf = Pf = Af = 1; break;
			default:
				fprintf(stderr,
					"usage: %s [-hSsrpAa] file ...\n", Prog);
				return 2;
			}
	}

	if (i >= argc) {
		fprintf(stderr, "usage: %s [-hSsrpAa] file ...\n", Prog);
		return 2;
	}

	if (!(Hf | Sf | Symf | Rf | Pf | Af))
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
