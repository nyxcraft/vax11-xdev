#ifndef APSIM_LOADPARSE_H
#define APSIM_LOADPARSE_H

#include <stdint.h>
#include <stddef.h>

/* Dependency-free parsers for the two guest image formats apsim loads: VAX
 * a.out and ELF32-VAX.  Each validates a WHOLE-FILE byte buffer and fills a
 * descriptor.  They deliberately touch nothing but the buffer and the output
 * struct: no guest memory, no globals, no filesystem, and -- unlike the loader
 * they were split out of -- they never die()/exit().  Every malformed input is
 * a returned error code.
 *
 * This is the highest-value hostile-input boundary in the threat model (a
 * guest-supplied image with attacker-chosen sizes/offsets), so it is isolated
 * here with no apsim dependencies: the loader (apsim_load.c) calls these and
 * then applies the result to guest memory, and the fuzz target
 * (tests/fuzz/fuzz_load.c) drives exactly the same code.  A LOAD_OK result is a
 * contract: every returned offset/length lies within [0,len] and every
 * PT_LOAD's filesz <= memsz, so the loader's guest_write(vaddr, buf+off, filesz)
 * can never read outside the buffer.  The fuzzer asserts that contract.
 */

enum load_err {
	LOAD_OK = 0,
	LOAD_E_SHORT,	 /* file too short to hold the fixed header */
	LOAD_E_MAGIC,	 /* not a recognized a.out / ELF magic */
	LOAD_E_ENCODING, /* ELF: not ELFCLASS32 / ELFDATA2LSB */
	LOAD_E_MACHINE,	 /* ELF: e_machine != EM_VAX */
	LOAD_E_PHENTSIZE,/* ELF: e_phentsize != 32 */
	LOAD_E_PHRANGE,	 /* ELF: program-header table lies outside the file */
	LOAD_E_INTERP,	 /* ELF: PT_INTERP body lies outside the file */
	LOAD_E_FILESZ,	 /* ELF: p_filesz > p_memsz */
	LOAD_E_SEGRANGE, /* a segment / text / data extends past the file */
	LOAD_E_TOOMANY	 /* more PT_LOAD segments than we model */
};

const char *load_strerror(enum load_err e);

/* ---- VAX a.out ---- */

struct aout_image {
	uint32_t magic, text, data, bss, entry;
	uint32_t toff; /* file offset of the text image (32, or 1024 for ZMAGIC) */

	/* NetBSD/OpenBSD MID-tagged a.out: the machine id is packed into the
	 * first longword, the 32-byte header maps as the head of the text
	 * segment (toff 0, a_text counts it), and the image loads at txtaddr
	 * (0x1000, page 0 unmapped) rather than 0. */
	uint32_t txtaddr; /* VA the text segment loads at (0, or 0x1000 midtag) */
	int	 midtag;
};

/* NetBSD/OpenBSD stamp the machine id and flags into the first longword:
 * htobe32(flags<<26 | mid<<16 | magic).  Read little-endian (as apsim reads
 * the file) that word has its high 16 bits SET, where a classic magic leaves
 * them zero -- exactly the discriminator the kernel's N_GETMAGIC uses.  Decode
 * the big-endian value and accept it only for a real magic with a nonzero mid.
 * Returns 1 and stores the magic when the word is MID-tagged. */
static inline int
aout_midmag(uint32_t le, uint32_t *magic)
{
	uint32_t be, mg, md;

	if (!(le & 0xffff0000u))
		return 0;

	be = ((le & 0xffu) << 24) | ((le & 0xff00u) << 8)
	     | ((le >> 8) & 0xff00u) | ((le >> 24) & 0xffu);
	mg = be & 0xffffu;
	md = (be >> 16) & 0x3ffu;

	if (!md || (mg != 0407 && mg != 0410 && mg != 0413 && mg != 0314))
		return 0;

	if (magic)
		*magic = mg;

	return 1;
}

enum load_err parse_aout(const unsigned char *b, size_t len, struct aout_image *out);

/* ---- ELF32-VAX ---- */

/* A cap far above any real VAX image (2-4 PT_LOADs is typical) so the parsed
 * segment table fits on the stack; a pathological phdr count returns E_TOOMANY. */
#define LOAD_MAX_SEG 64

struct elf_seg {
	uint32_t vaddr, off, filesz, memsz;
};

struct elf_image {
	uint32_t entry;		    /* e_entry, raw (no base applied) */
	uint32_t phoff, phentsize, phnum;
	uint32_t phdr_va;	    /* VA the phdrs map at (for AT_PHDR), 0 if none */
	uint32_t top;		    /* highest mapped VA (vaddr+memsz), for the brk */
	int nseg;
	struct elf_seg seg[LOAD_MAX_SEG];
	int has_interp;
	char interp[256];	    /* PT_INTERP path, always NUL-terminated */
};

/* `base` is added to every p_vaddr (nonzero only for an ET_DYN interpreter). */
enum load_err parse_elf(const unsigned char *b, size_t len, uint32_t base, struct elf_image *out);

#endif /* APSIM_LOADPARSE_H */
