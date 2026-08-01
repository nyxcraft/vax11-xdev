/*
 * vaxelfw.h -- write an ELF32-VAX relocatable from a decoded a.out.
 *
 * One encoder, two callers: vax11-objcopy -O elf32-vax and vax11-as -melf.
 * Kept here for the same reason vax11-objdump has no disassembler of its own --
 * the moment two encoders exist they can disagree, and the one that is wrong is
 * whichever nobody tested that day.
 */
#ifndef VAXELFW_H
#define VAXELFW_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "vaxobj.h"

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


static inline void
vew_ple32(unsigned char *p, uint32_t v)
{
	p[0] = (unsigned char)v;
	p[1] = (unsigned char)(v >> 8);
	p[2] = (unsigned char)(v >> 16);
	p[3] = (unsigned char)(v >> 24);
}

static inline void
vew_ple16(unsigned char *p, uint32_t v)
{
	p[0] = (unsigned char)v;
	p[1] = (unsigned char)(v >> 8);
}

/* Build the ELF.  Section order is fixed so the indices below are known:
 * 0 null, 1 .text, 2 .data, 3 .bss, 4 .rela.text, 5 .rela.data,
 * 6 .symtab, 7 .strtab, 8 .shstrtab. */
static inline int
vax_write_elf(const unsigned char *d, long n, const struct vo_exec *e,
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
		return -1;

	/* index 0 is the null symbol; 1..3 name the sections, which is what a
	 * segment-relative relocation refers to */
	nsym = 4;

	for (i = 1; i <= 3; i++) {
		unsigned char *q = syms + i * VO_ELFSYMSZ;

		q[12] = 3 << 0; /* STT_SECTION, STB_LOCAL */
		vew_ple16(q + 14, (uint32_t)i);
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
		vew_ple32(q, (uint32_t)strn);
		ty = s.type & VO_N_TYPE;

		/* An a.out symbol's value is an ADDRESS in the a.out image --
		 * data sits after text, bss after that -- while ELF st_value is
		 * an offset WITHIN ITS SECTION.  Copying it across unchanged
		 * leaves every data symbol too high by the text size, which a
		 * later link resolves to a plausible address inside the wrong
		 * section. */
		/* A COMMON symbol is N_UNDF with a NON-ZERO value, and the value
		 * is its SIZE, not an address -- that is how .comm reaches the
		 * linker in a.out.  ELF says the same thing differently:
		 * st_shndx SHN_COMMON, the size in st_size, and st_value
		 * carrying the alignment.  Treating it as an ordinary undefined
		 * symbol loses the size, and the link then fails with the name
		 * undefined even though the object declared it. */
		if (ty == 0 && s.value != 0) {
			vew_ple32(q + 4, 4);		/* alignment */
			vew_ple32(q + 8, s.value);	/* size */
		}
		else
			vew_ple32(q + 4,
			      ty == VO_N_DATA  ? s.value - e->text
			      : ty == VO_N_BSS ? s.value - e->text - e->data
					       : s.value);
		vew_ple16(q + 14,
		      ty == VO_N_TEXT   ? 1
		      : ty == VO_N_DATA ? 2
		      : ty == VO_N_BSS	? 3
		      : ty == VO_N_ABS	? (uint32_t)VO_SHN_ABS
		      : (ty == 0 && s.value != 0) ? (uint32_t)VO_SHN_COMMON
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

			/* the addend lives in this segment's own bytes, and
			 * r.address is input-controlled -- require the whole
			 * nb-byte field to lie inside the segment (hence inside
			 * the file image).  Reject a malformed relocation rather
			 * than read past the end. */
			{
				long segoff = e->txtoff + (i ? (long)e->text : 0);
				long seglen = i ? (long)e->data : (long)e->text;

				if ((long)r.address + nb > seglen
				    || segoff + (long)r.address + nb > n)
					return -1;
			}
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
			else {
				/* A relocation against a SECTION needs the
				 * section's a.out base taken back out of the
				 * addend.  a.out lays text, data and bss in
				 * one flat space -- data starts at a_text --
				 * and the stored field encodes the target as
				 * an address in it.  The ELF section symbol
				 * has value 0 and gets its address at link
				 * time, so leaving the flat base in the addend
				 * adds it twice.
				 *
				 * An external symbol needs no such correction,
				 * its value being 0 on both sides, which is
				 * why a call to an undefined symbol resolved
				 * correctly while `movl datum,r0' landed
				 * a_text bytes past the datum -- inside
				 * whatever the linker placed next. */
				/* Mask N_EXT off first.  For a relocation against
				 * a SEGMENT, symbolnum holds the segment type,
				 * and as sets N_EXT in it when the symbol it
				 * resolved was a .globl -- so a call to a
				 * global defined in the same file arrives as
				 * N_TEXT|N_EXT, which is 5 and not 4.  Testing
				 * for equality let that fall through to .bss,
				 * and the call landed wherever bss happened to
				 * be placed. */
				switch (r.symbolnum & VO_N_TYPE) {
				case VO_N_TEXT:
					sym = 1;
					break;

				case VO_N_DATA: {
					sym = 2;
					addend -= (long)e->text;
					break;
				}

				default:
					sym = 3;
					addend -= (long)(e->text + e->data);
					break;
				}
			}

			vew_ple32(q, r.address);
			vew_ple32(q + 4, ((uint32_t)sym << 8) | (uint32_t)ty);
			vew_ple32(q + 8, (uint32_t)addend);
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
	vew_ple16(eh + 16, 1);		 /* ET_REL */
	vew_ple16(eh + 18, VO_EM_VAX);
	vew_ple32(eh + 20, 1);
	vew_ple32(eh + 32, (uint32_t)shoff);
	vew_ple16(eh + 40, VO_EHDRSZ);
	vew_ple16(eh + 46, VO_SHDRSZ);
	vew_ple16(eh + 48, 9);
	vew_ple16(eh + 50, 8);

	sh = calloc(9, VO_SHDRSZ);

	if (!sh)
		return -1;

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

			vew_ple32(q, (uint32_t)shnm[S[k].nm + (k ? 1 : 0) - (k ? 1 : 0)]);
			vew_ple32(q, (uint32_t)shnm[k]);
			vew_ple32(q + 4, (uint32_t)S[k].ty);
			vew_ple32(q + 8, (uint32_t)S[k].fl);
			vew_ple32(q + 16, (uint32_t)S[k].off);
			vew_ple32(q + 20, (uint32_t)S[k].sz);
			vew_ple32(q + 24, (uint32_t)S[k].lnk);
			vew_ple32(q + 28, (uint32_t)S[k].inf);
			vew_ple32(q + 32, 4);
			vew_ple32(q + 36, (uint32_t)S[k].ent);
		}
	}

	o = fopen(dst, "wb");

	if (!o)
		return -1;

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
	return 0;
}


#endif /* VAXELFW_H */
