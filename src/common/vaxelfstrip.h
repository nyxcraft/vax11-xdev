/*
 * vaxelfstrip.h -- remove sections from an ELF32-VAX image, in memory.
 *
 * One remover, two callers: vax11-strip and vax11-objcopy, so the two cannot
 * disagree about what "strip an ELF" means (the same reason vaxelfw.h holds the
 * one a.out->ELF encoder).  Given a linked ELF -- an executable or shared
 * object, which is what the NetBSD/OpenBSD universes ship -- and a choice of
 * what to drop, it produces a new, compacted image with the section header
 * table, the section file offsets, the sh_link/sh_info indices and the ELF
 * header's e_shoff/e_shnum/e_shstrndx all fixed up.
 *
 * What it will NOT touch is anything loaded.  An allocated section is never
 * dropped -- so the static .symtab/.strtab go but the dynamic .dynsym/.dynstr
 * and the allocated .rela.* stay -- and because nothing before the first
 * removed byte moves, the program headers remain correct without being
 * rewritten.  A layout in which a kept, allocated section sits behind a dropped
 * one (which standard ELF never produces) is refused rather than repacked.
 *
 * Returns 1 with *out/*outn set (a malloc'd image the caller frees) on success,
 * 0 if there was nothing to remove (leave the file alone), or -1 on error or a
 * refused layout.
 */
#ifndef VAXELFSTRIP_H
#define VAXELFSTRIP_H

#include <stdlib.h>
#include <string.h>

#include "vaxobj.h"

#define VES_SYMBOLS 1	/* drop .symtab, its .strtab, and .symtab_shndx */
#define VES_DEBUG   2	/* drop .stab, .stabstr and .debug* */

#define VES_SHT_RELA	 4
#define VES_SHT_REL	 9
#define VES_SHT_SYMTAB_SHNDX 18

static void
ves_ple32(unsigned char *p, uint32_t v)
{
	p[0] = (unsigned char)v;
	p[1] = (unsigned char)(v >> 8);
	p[2] = (unsigned char)(v >> 16);
	p[3] = (unsigned char)(v >> 24);
}

static void
ves_ple16(unsigned char *p, uint32_t v)
{
	p[0] = (unsigned char)v;
	p[1] = (unsigned char)(v >> 8);
}

/* A debug section by name -- the DWARF/stabs blocks strip-debug removes. */
static int
ves_isdebug(const char *nm)
{
	return !strcmp(nm, ".stab") || !strcmp(nm, ".stabstr")
	    || !strcmp(nm, ".line") || !strncmp(nm, ".debug", 6)
	    || !strncmp(nm, ".gnu.debuglto", 13);
}

static int
ves_strip(const unsigned char *d, long n, const struct vo_exec *e,
	  int what, unsigned char **out, long *outn)
{
	long shnum = e->shnum, shent = e->shentsize, shoff = e->shoff;
	long i, cut, cur, newshoff, nmbase = 0, kept = 0;
	int *drop, *newidx, any = 0, alloc_after = 0;
	long *newoff, *placed;
	unsigned char *o;

	if (e->fmt != VO_ELF32 || shnum <= 0 || shent != VO_SHDRSZ
	    || shoff <= 0 || shoff + shnum * shent > n)
		return -1;

	if (e->shstrndx > 0 && e->shstrndx < shnum) {
		long ss = shoff + e->shstrndx * shent;

		if (ss + VO_SHDRSZ <= n)
			nmbase = (long)vo_le32(d + ss + 16);
	}

	drop = calloc((size_t)shnum, sizeof *drop);
	newidx = calloc((size_t)shnum, sizeof *newidx);
	newoff = calloc((size_t)shnum, sizeof *newoff);
	placed = calloc((size_t)shnum, sizeof *placed);

	if (!drop || !newidx || !newoff || !placed) {
		free(drop); free(newidx); free(newoff); free(placed);
		return -1;
	}

	/* Decide what to drop.  Never the null entry, never the section-name
	 * table, never anything allocated. */
	for (i = 1; i < shnum; i++) {
		long sh = shoff + i * shent;
		uint32_t ty = vo_le32(d + sh + 4), fl = vo_le32(d + sh + 8);
		uint32_t nmo = vo_le32(d + sh);
		const char *nm = "";

		/* Only treat the name as a C string once a terminating NUL is
		 * proven to occur before the file ends -- otherwise the strcmp/
		 * strncmp in ves_isdebug() would read past the mapped input. */
		if (nmbase && nmbase + (long)nmo < n
		    && memchr(d + nmbase + nmo, 0,
			      (size_t)(n - nmbase - (long)nmo)))
			nm = (const char *)(d + nmbase + nmo);

		if (i == e->shstrndx || (fl & VO_SHF_ALLOC))
			continue;

		if ((what & VES_SYMBOLS)
		    && (ty == VO_SHT_SYMTAB || ty == VES_SHT_SYMTAB_SHNDX)) {
			drop[i] = 1;

			if (ty == VO_SHT_SYMTAB) {
				uint32_t lk = vo_le32(d + sh + 24); /* its strtab */

				if (lk > 0 && lk < (uint32_t)shnum
				    && (long)lk != e->shstrndx
				    && !(vo_le32(d + shoff + (long)lk * shent + 8)
					 & VO_SHF_ALLOC))
					drop[lk] = 1;
			}
		}

		if ((what & VES_DEBUG) && ves_isdebug(nm))
			drop[i] = 1;
	}

	/* A relocation section that resolved against a symbol table we are
	 * removing has nothing left to point at -- drop it too, so a stripped
	 * relocatable object stays consistent rather than dangling.  In a linked
	 * executable the live relocations are .rela.dyn/.plt, which are allocated
	 * and so were never eligible to be dropped. */
	if (what & VES_SYMBOLS)
		for (i = 1; i < shnum; i++) {
			long sh = shoff + i * shent;
			uint32_t ty = vo_le32(d + sh + 4), fl = vo_le32(d + sh + 8);
			uint32_t lk = vo_le32(d + sh + 24);

			if (drop[i] || (fl & VO_SHF_ALLOC))
				continue;

			if ((ty == VES_SHT_REL || ty == VES_SHT_RELA)
			    && lk > 0 && lk < (uint32_t)shnum && drop[lk])
				drop[i] = 1;
		}

	for (i = 0; i < shnum; i++)
		if (drop[i])
			any = 1;

	if (!any) {
		free(drop); free(newidx); free(newoff); free(placed);
		return 0; /* nothing to strip */
	}

	/* The cut: the lowest file offset of any dropped section that occupies
	 * file space.  Everything below it is preserved byte-for-byte (header,
	 * program headers, every loaded section); everything kept above it is
	 * repacked. */
	cut = -1;

	for (i = 0; i < shnum; i++)
		if (drop[i]) {
			long sh = shoff + i * shent;
			uint32_t ty = vo_le32(d + sh + 4);
			long of = (long)vo_le32(d + sh + 16),
			     sz = (long)vo_le32(d + sh + 20);

			if (ty != VO_SHT_NOBITS && sz && (cut < 0 || of < cut))
				cut = of;
		}

	if (cut < 0)
		cut = shoff; /* only empty sections dropped: just shrink the SHT */

	/* Refuse to move loaded bytes: no kept, allocated, file-backed section
	 * may lie at or past the cut. */
	for (i = 1; i < shnum; i++)
		if (!drop[i]) {
			long sh = shoff + i * shent;
			uint32_t ty = vo_le32(d + sh + 4), fl = vo_le32(d + sh + 8);
			long of = (long)vo_le32(d + sh + 16),
			     sz = (long)vo_le32(d + sh + 20);

			if (ty != VO_SHT_NOBITS && sz && of >= cut
			    && (fl & VO_SHF_ALLOC))
				alloc_after = 1;
		}

	if (alloc_after) {
		free(drop); free(newidx); free(newoff); free(placed);
		return -1;
	}

	for (i = 0; i < shnum; i++)
		if (!drop[i])
			newidx[i] = (int)kept++;

	o = calloc(1, (size_t)(n ? n : 1)); /* output <= input, so n is an upper bound */

	if (!o) {
		free(drop); free(newidx); free(newoff); free(placed);
		return -1;
	}

	if (cut < 0 || cut > n) {	/* a dropped section's offset was bogus */
		free(drop); free(newidx); free(newoff); free(placed); free(o);
		return -1;
	}
	memcpy(o, d, (size_t)cut);
	cur = cut;

	/* Kept sections below the cut keep their place; those at/after it get
	 * repacked in file-offset order.  NOBITS sections own no file bytes. */
	for (i = 1; i < shnum; i++)
		if (!drop[i]) {
			long of = (long)vo_le32(d + shoff + i * shent + 16);

			if (of < cut) {
				newoff[i] = of;
				placed[i] = 1;
			}
		}

	for (;;) {
		long best = -1, bestoff = 0;

		for (i = 1; i < shnum; i++)
			if (!drop[i] && !placed[i]) {
				long sh = shoff + i * shent;
				uint32_t ty = vo_le32(d + sh + 4),
					 sz = vo_le32(d + sh + 20);
				long of = (long)vo_le32(d + sh + 16);

				if (ty == VO_SHT_NOBITS || !sz)
					continue;

				if (best < 0 || of < bestoff)
					best = i, bestoff = of;
			}

		if (best < 0)
			break;

		{
			long sh = shoff + best * shent;
			long of = (long)vo_le32(d + sh + 16),
			     sz = (long)vo_le32(d + sh + 20),
			     al = (long)vo_le32(d + sh + 32);

			/* Source must lie inside the input; alignment must be a
			 * sane power of two; and after aligning, the destination
			 * must lie inside the output (allocated to n bytes).
			 * Reject a malformed section rather than read or write
			 * past either buffer. */
			if (of < 0 || sz < 0 || of > n || sz > n - of
			    || (al > 1 && ((al & (al - 1)) != 0 || al > n))) {
				free(drop); free(newidx); free(newoff);
				free(placed); free(o);
				return -1;
			}
			if (al > 1)
				cur = (cur + al - 1) & ~(al - 1);
			if (cur < 0 || sz > n - cur) {
				free(drop); free(newidx); free(newoff);
				free(placed); free(o);
				return -1;
			}
			memcpy(o + cur, d + of, (size_t)sz);
			newoff[best] = cur;
			placed[best] = 1;
			cur += sz;
		}
	}

	/* Any NOBITS or already-below-cut kept section still needs its recorded
	 * offset; NOBITS ones simply keep the original. */
	for (i = 1; i < shnum; i++)
		if (!drop[i] && !placed[i])
			newoff[i] = (long)vo_le32(d + shoff + i * shent + 16);

	cur = (cur + 3) & ~3L;
	newshoff = cur;

	/* Rebuild the section header table. */
	for (i = 0; i < shnum; i++) {
		long sh, q;
		uint32_t ty, lk, inf;

		if (drop[i])
			continue;

		sh = shoff + i * shent;
		q = newshoff + (long)newidx[i] * VO_SHDRSZ;
		ty = vo_le32(d + sh + 4);

		memcpy(o + q, d + sh, VO_SHDRSZ);	 /* name/type/flags/addr/... */
		ves_ple32(o + q + 16, (uint32_t)newoff[i]); /* new file offset */

		lk = vo_le32(d + sh + 24);

		if (lk > 0 && lk < (uint32_t)shnum)
			ves_ple32(o + q + 24, drop[lk] ? 0 : (uint32_t)newidx[lk]);

		if (ty == VES_SHT_REL || ty == VES_SHT_RELA) {
			inf = vo_le32(d + sh + 28);

			if (inf > 0 && inf < (uint32_t)shnum)
				ves_ple32(o + q + 28,
					  drop[inf] ? 0 : (uint32_t)newidx[inf]);
		}
	}

	/* Fix the ELF header: section table location, count, and name index. */
	ves_ple32(o + 32, (uint32_t)newshoff);
	ves_ple16(o + 48, (uint32_t)kept);
	ves_ple16(o + 50, (uint32_t)newidx[e->shstrndx]);

	*out = o;
	*outn = newshoff + kept * VO_SHDRSZ;

	free(drop); free(newidx); free(newoff); free(placed);
	return 1;
}

#endif /* VAXELFSTRIP_H */
