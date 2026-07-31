/* Pure, dependency-free parsers for VAX a.out and ELF32-VAX guest images.
 * See apsim_loadparse.h for the contract.  Nothing here calls into apsim; it is
 * compiled both into the simulator (apsim_load.c applies the result) and, on its
 * own, into the loader fuzz target.
 */

#include "apsim_loadparse.h"
#include <string.h>

#define OMAGIC 0407
#define NMAGIC 0410
#define ZMAGIC 0413
#define EM_VAX 75

static uint32_t
rd32le(const unsigned char *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint32_t
rd16le(const unsigned char *p)
{
	return p[0] | p[1] << 8;
}

const char *
load_strerror(enum load_err e)
{
	switch (e) {
	case LOAD_OK:		return "ok";
	case LOAD_E_SHORT:	return "file too short for its header";
	case LOAD_E_MAGIC:	return "not a VAX a.out or ELF image (bad magic)";
	case LOAD_E_ENCODING:	return "not ELFCLASS32 / ELFDATA2LSB";
	case LOAD_E_MACHINE:	return "ELF e_machine is not EM_VAX";
	case LOAD_E_PHENTSIZE:	return "ELF e_phentsize is not 32";
	case LOAD_E_PHRANGE:	return "ELF program-header table exceeds the file";
	case LOAD_E_INTERP:	return "PT_INTERP body exceeds the file";
	case LOAD_E_FILESZ:	return "PT_LOAD p_filesz exceeds p_memsz";
	case LOAD_E_SEGRANGE:	return "segment/text/data extends past the file";
	case LOAD_E_TOOMANY:	return "too many PT_LOAD segments";
	}

	return "unknown load error";
}

enum load_err
parse_aout(const unsigned char *b, size_t len, struct aout_image *o)
{
	memset(o, 0, sizeof *o);

	if (len < 32)
		return LOAD_E_SHORT;

	o->magic = rd32le(b + 0);
	o->text	 = rd32le(b + 4);
	o->data	 = rd32le(b + 8);
	o->bss	 = rd32le(b + 12);
	o->entry = rd32le(b + 20);

	{
		uint32_t mag;

		if (aout_midmag(o->magic, &mag)) {
			/* NetBSD/OpenBSD: the header maps as the first bytes of the
			 * text segment (toff 0), so the image loads at 0x1000 with
			 * page 0 unmapped; a_text already counts the header. */
			o->magic = mag;
			o->midtag = 1;
			o->txtaddr = 4096;	/* AOUT_LDPGSZ, VAX a.out page */
			o->toff = 0;
		} else if (o->magic == OMAGIC || o->magic == NMAGIC
			   || o->magic == ZMAGIC) {
			o->toff = (o->magic == ZMAGIC) ? 1024 : 32;
		} else {
			return LOAD_E_MAGIC;
		}
	}

	/* text + data must lie within the file after the header (64-bit so the
	 * attacker-controlled 32-bit sizes cannot wrap the comparison). */
	if ((uint64_t)o->toff + (uint64_t)o->text + o->data > (uint64_t)len)
		return LOAD_E_SEGRANGE;

	return LOAD_OK;
}

enum load_err
parse_elf(const unsigned char *b, size_t len, uint32_t base, struct elf_image *o)
{
	uint32_t i;

	memset(o, 0, sizeof *o);

	if (len < 52)
		return LOAD_E_SHORT;

	if (b[0] != 0x7f || b[1] != 'E' || b[2] != 'L' || b[3] != 'F')
		return LOAD_E_MAGIC;

	if (b[4] != 1 || b[5] != 1) /* EI_CLASS=ELFCLASS32, EI_DATA=ELFDATA2LSB */
		return LOAD_E_ENCODING;

	if (rd16le(b + 18) != EM_VAX)
		return LOAD_E_MACHINE;

	o->entry     = rd32le(b + 24);
	o->phoff     = rd32le(b + 28);
	o->phentsize = rd16le(b + 42);
	o->phnum     = rd16le(b + 44);

	/* The loop reads exactly-32-byte program headers, so require e_phentsize
	 * == 32 and the whole table within the file.  Doing the range check in
	 * 64-bit also guarantees each per-iteration (phoff + i*phentsize) offset
	 * stays in range without a uint32 wrap. */
	if (o->phnum && o->phentsize != 32)
		return LOAD_E_PHENTSIZE;

	if ((uint64_t)o->phoff + (uint64_t)o->phnum * o->phentsize > (uint64_t)len)
		return LOAD_E_PHRANGE;

	for (i = 0; i < o->phnum; i++) {
		const unsigned char *ph = b + o->phoff + (size_t)i * o->phentsize;
		uint32_t ptype = rd32le(ph + 0), poff = rd32le(ph + 4);
		uint32_t pvaddr = rd32le(ph + 8) + base;
		uint32_t pfilesz = rd32le(ph + 16), pmemsz = rd32le(ph + 20);

		if (ptype == 3) { /* PT_INTERP -- copy the (bounded) path */
			uint32_t n = pfilesz > 255 ? 255 : pfilesz;

			if ((uint64_t)poff + n > (uint64_t)len)
				return LOAD_E_INTERP;

			memcpy(o->interp, b + poff, n);
			o->interp[n] = 0;
			o->has_interp = 1;
			continue;
		}

		if (ptype != 1) /* PT_LOAD only */
			continue;

		if (pfilesz > pmemsz) /* the file image cannot exceed the memory image */
			return LOAD_E_FILESZ;

		if (pfilesz && (uint64_t)poff + pfilesz > (uint64_t)len)
			return LOAD_E_SEGRANGE;

		if (o->nseg >= LOAD_MAX_SEG)
			return LOAD_E_TOOMANY;

		o->seg[o->nseg].vaddr  = pvaddr;
		o->seg[o->nseg].off    = poff;
		o->seg[o->nseg].filesz = pfilesz;
		o->seg[o->nseg].memsz  = pmemsz;
		o->nseg++;

		if (poff <= o->phoff && o->phoff < poff + pfilesz) /* segment holding the phdrs */
			o->phdr_va = pvaddr + (o->phoff - poff);

		if (pvaddr + pmemsz > o->top)
			o->top = pvaddr + pmemsz; /* bss tail reads as 0 (calloc'd guest pages) */
	}

	return LOAD_OK;
}
