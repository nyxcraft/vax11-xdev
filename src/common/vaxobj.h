/*
 * vaxobj.h -- the VAX object formats, and how to tell them apart.
 *
 * `nm' and `strip' need the same three facts from a file -- where the symbols
 * are, what one looks like, and where the names live -- and the answer differs
 * by personality in a way that is easy to miss, because the two a.out variants
 * have headers of the SAME SIZE with different fields in them.
 *
 *   VO_AOUT_BSD   4.0BSD onward, and every Ultrix.
 *                 exec: int a_magic, then text/data/bss/syms/entry/trsize/drsize
 *                 nlist: { long n_strx; u_char n_type; char n_other;
 *                          short n_desc; u_long n_value; }   -- 12 bytes
 *                 Names live in a string table after the symbols, whose first
 *                 longword is its own length.
 *
 *   VO_AOUT_SYS3  System III, and the V7 lineage before it.
 *                 exec: short a_magic, short a_stamp, then the same fields
 *                 nlist: { char n_name[8]; char n_type; char n_other;
 *                          short n_desc; u_long n_value; }   -- 16 bytes
 *                 The name is IN the entry, blank/NUL padded to 8, and there is
 *                 no string table at all.
 *
 * Both headers are 32 bytes.  Both start with 0407, 0410 or 0413 in the first
 * two bytes.  What differs is everything after: a BSD magic occupies four bytes
 * so bytes 2..3 are zero, where System III spends them on a_stamp; and a BSD
 * symbol table divides by 12 where a System III one divides by 16.  Reading a
 * System III object as BSD does not fail -- it walks the symbols at the wrong
 * stride and reads names out of a string table that is not there, which yields
 * plausible garbage rather than an error.  Hence obj_detect() below tests both
 * and refuses to guess when neither fits.
 *
 *   VO_ELF32      NetBSD 10/vax.  A different world, and decoded here too: the
 *                 section headers say where everything is, so the symbol table
 *                 is found by TYPE (SHT_SYMTAB) rather than by arithmetic on
 *                 the header the way a.out needs.  That is the substantive
 *                 difference -- an a.out symbol table is wherever text, data
 *                 and relocation leave it, and an ELF one says where it is.
 */
#ifndef VAXOBJ_H
#define VAXOBJ_H

#include <stdint.h>
#include <string.h>

enum vo_fmt {
	VO_UNKNOWN = 0,
	VO_AOUT_BSD,  /* 4.0BSD..4.3BSD, Ultrix: 12-byte nlist + string table */
	VO_AOUT_SYS3, /* System III / V7 lineage: 16-byte nlist, inline names */
	VO_ELF32      /* NetBSD 10/vax */
};

#define VO_EXECSZ   32
#define VO_QMAGIC	0314   /* NetBSD/OpenBSD "compact" demand-load magic */
#define VO_MID_VAX	0x096  /* a_midmag machine id for VAX (sys/aout_mids.h) */
#define VO_AOUT_LDPGSZ	4096   /* VAX a.out logical page (machine/aout_machdep.h) */

/* ELF32, little-endian, as NetBSD/vax writes it. */
#define VO_EHDRSZ   52
#define VO_SHDRSZ   40
#define VO_PHDRSZ   32
#define VO_ELFSYMSZ 16
#define VO_EM_VAX   75

#define VO_SHT_PROGBITS 1
#define VO_SHT_SYMTAB	2
#define VO_SHT_STRTAB	3
#define VO_SHT_NOBITS	8
#define VO_SHF_ALLOC	0x2
#define VO_SHF_WRITE	0x1
#define VO_SHF_EXECINSTR 0x4

#define VO_SHN_UNDEF  0
#define VO_SHN_ABS    0xfff1
#define VO_SHN_COMMON 0xfff2

#define VO_STB_LOCAL  0
#define VO_STB_GLOBAL 1
#define VO_STB_WEAK   2
#define VO_STT_OBJECT 1 /* st_info type: a data object (vs a function) -- nm
			 * shows a weak object as V/v, a weak function as W/w */
#define VO_NL_BSD   12
#define VO_NL_SYS3  16
#define VO_S3_NAMSZ 8

/* the decoded exec header, in whichever flavour it arrived */
struct vo_exec {
	enum vo_fmt fmt;
	uint32_t    magic;
	uint32_t    stamp; /* System III only; 0 elsewhere */
	uint32_t    text, data, bss, syms, entry, trsize, drsize;
	long	    txtoff, symoff, stroff;

	/* NetBSD/OpenBSD MID-tagged a.out (VO_AOUT_BSD, midtag=1): the 32-byte
	 * exec header maps as the first bytes of the text segment, so text loads
	 * at txtaddr (0x1000, page 0 unmapped) rather than 0, and a_text counts
	 * the header -- there is no 1024-byte ZMAGIC hole to skip. */
	int	    midtag;
	uint32_t    txtaddr;

	/* ELF only.  symoff/syms/stroff above are filled in for ELF as well,
	 * from the SHT_SYMTAB section and the section it links to, so a caller
	 * that only wants symbols need not know which format it has. */
	uint32_t    machine;
	long	    shoff, shnum, shentsize, shstrndx, phoff, phnum, phentsize;
	long	    strsz;
};

/* one symbol, normalised */
struct vo_sym {
	char	 name[256];
	uint32_t value;
	uint32_t size;	/* ELF st_size; 0 for a.out.  A COMMON carries its
			 * SIZE here and its alignment in value -- reading
			 * value as the size is how every ELF common in a link
			 * once landed at bss+4, all of them overlapping. */
	int	 type;	/* raw n_type */
	int	 other;
	int	 desc;
};

#define VO_N_UNDF 0x0
#define VO_N_ABS  0x2
#define VO_N_TEXT 0x4
#define VO_N_DATA 0x6
#define VO_N_BSS  0x8
#define VO_N_FN	  0x1f
#define VO_N_EXT  0x01
#define VO_N_TYPE 0x1e
#define VO_N_STAB 0xe0 /* any bit here means a debugger entry, not a symbol */

static inline uint32_t
vo_le32(const unsigned char *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16)
	       | ((uint32_t)p[3] << 24);
}

static inline uint32_t
vo_le16(const unsigned char *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

static inline int
vo_badmag(uint32_t m)
{
	return m != 0407 && m != 0410 && m != 0413;
}

/* NetBSD/OpenBSD stamp the machine id and flags into the first longword:
 * htobe32(flags<<26 | mid<<16 | magic).  Read little-endian (m32) that word
 * has its high 16 bits SET -- a classic magic leaves them zero -- so that is
 * the discriminator, exactly as the kernel's N_GETMAGIC does.  Decode the
 * big-endian value and accept it only for a real magic with a nonzero mid, so
 * a System III a_stamp (whose byte order fails the magic test) is not mistaken
 * for one.  Returns 1 and fills magic/mid when the word is MID-tagged. */
static inline int
vo_midmag(uint32_t m32, uint32_t *magic, uint32_t *mid)
{
	uint32_t be, mg, md;

	if (!(m32 & 0xffff0000u))
		return 0;

	be = ((m32 & 0xffu) << 24) | ((m32 & 0xff00u) << 8)
	     | ((m32 >> 8) & 0xff00u) | ((m32 >> 24) & 0xffu);
	mg = be & 0xffffu;
	md = (be >> 16) & 0x3ffu;

	if (!md || (vo_badmag(mg) && mg != VO_QMAGIC))
		return 0;

	if (magic)
		*magic = mg;

	if (mid)
		*mid = md;

	return 1;
}

/* Decide what `d' is and fill in `e'.  `n' is the whole object's length, which
 * is what makes the "does the symbol table fit" test possible -- the strongest
 * discriminator available when a_stamp happens to be zero. */
static inline int
vo_detect(const unsigned char *d, long n, struct vo_exec *e)
{
	uint32_t m32, m16, stamp, mmag = 0;
	long txt = 0;	/* the ZMAGIC/exec text-file offset; 0 on the midtag path,
			 * which must never reach the txt-using discriminator below */

	memset(e, 0, sizeof *e);

	if (n >= 16 && d[0] == 0x7f && !memcmp(d + 1, "ELF", 3)) {
		long i;

		e->fmt = VO_ELF32;

		/* ELFCLASS32 and ELFDATA2LSB.  Anything else is not what a VAX
		 * wrote, and reading it with little-endian fetches would give
		 * numbers rather than an error. */
		if (n < VO_EHDRSZ || d[4] != 1 || d[5] != 1)
			return 1;

		e->machine = vo_le16(d + 18);
		e->entry = vo_le32(d + 24);
		e->phoff = (long)vo_le32(d + 28);
		e->shoff = (long)vo_le32(d + 32);
		e->phentsize = (long)vo_le16(d + 42);
		e->phnum = (long)vo_le16(d + 44);
		e->shentsize = (long)vo_le16(d + 46);
		e->shnum = (long)vo_le16(d + 48);
		e->shstrndx = (long)vo_le16(d + 50);

		/* Find the symbol table by TYPE, and its names through the
		 * section it links to -- not by position.  A stripped ELF
		 * simply has no SHT_SYMTAB, which is why syms staying zero
		 * here is a normal answer rather than a failure. */
		if (e->shentsize >= VO_SHDRSZ && e->shoff > 0)
			for (i = 0; i < e->shnum; i++) {
				long sh = e->shoff + i * e->shentsize;
				uint32_t ty, lnk;

				if (sh + VO_SHDRSZ > n)
					break;

				ty = vo_le32(d + sh + 4);

				if (ty != VO_SHT_SYMTAB)
					continue;

				e->symoff = (long)vo_le32(d + sh + 16);
				e->syms = vo_le32(d + sh + 20);
				lnk = vo_le32(d + sh + 24);

				if ((long)lnk < e->shnum) {
					long st = e->shoff + (long)lnk * e->shentsize;

					if (st + VO_SHDRSZ <= n) {
						e->stroff = (long)vo_le32(d + st + 16);
						e->strsz = (long)vo_le32(d + st + 20);
					}
				}

				break;
			}

		return 1;
	}

	if (n < VO_EXECSZ)
		return 0;

	m32 = vo_le32(d);
	m16 = vo_le16(d);
	stamp = vo_le16(d + 2);

	e->text = vo_le32(d + 4);
	e->data = vo_le32(d + 8);
	e->bss = vo_le32(d + 12);
	e->syms = vo_le32(d + 16);
	e->entry = vo_le32(d + 20);
	e->trsize = vo_le32(d + 24);
	e->drsize = vo_le32(d + 28);

	if (!vo_badmag(m32) && stamp == 0)
		e->fmt = VO_AOUT_BSD;
	else if (vo_midmag(m32, &mmag, NULL))
		e->fmt = VO_AOUT_BSD, e->midtag = 1;
	else if (!vo_badmag(m16))
		e->fmt = VO_AOUT_SYS3;
	else
		return 0;

	if (e->midtag) {
		/* The header maps as the head of the text segment (VO_AOUT_LDPGSZ,
		 * page 0 unmapped), and a_text already counts it, so the symbol
		 * table follows text+data with no ZMAGIC hole to skip. */
		e->magic = mmag;
		e->stamp = 0;
		e->txtaddr = VO_AOUT_LDPGSZ;
		e->txtoff = 0;
		e->symoff = (long)e->text + (long)e->data + (long)e->trsize
			    + (long)e->drsize;
		e->stroff = e->symoff + (long)e->syms;
	} else {
		e->magic = (e->fmt == VO_AOUT_BSD) ? m32 : m16;
		e->stamp = (e->fmt == VO_AOUT_BSD) ? 0 : stamp;
		txt = (e->magic == 0413) ? 1024 : VO_EXECSZ;
		e->txtoff = txt;
		e->symoff = txt + (long)e->text + (long)e->data + (long)e->trsize
			    + (long)e->drsize;
		e->stroff = e->symoff + (long)e->syms;
	}

	/* The string-table test, which is the only one that discriminates when
	 * a_syms divides by BOTH strides -- 1536 bytes is 128 BSD entries or 96
	 * System III ones, and 3BSD's kernel objects are full of such sizes.
	 * A BSD object's string table opens with its own length, and that
	 * length runs to the end of the file.  A System III object has no
	 * string table at all, so what sits at that offset is whatever came
	 * next, and it almost never looks like a plausible length. */
	if (e->fmt == VO_AOUT_BSD && !e->midtag && e->syms && !(e->syms % VO_NL_SYS3)
	    && !vo_badmag(m16)) {
		long so = txt + (long)e->text + (long)e->data + (long)e->trsize
			  + (long)e->drsize + (long)e->syms;
		int bsd_ok = 0;

		if (so + 4 <= n) {
			uint32_t sl = vo_le32(d + so);

			bsd_ok = (sl >= 4 && so + (long)sl <= n
				  && so + (long)sl >= n - 3);
		}

		if (!bsd_ok) {
			e->fmt = VO_AOUT_SYS3;
			e->magic = m16;
			e->stamp = stamp;
			txt = (e->magic == 0413) ? 1024 : VO_EXECSZ;
			e->txtoff = txt;
			e->symoff = txt + (long)e->text + (long)e->data
				    + (long)e->trsize + (long)e->drsize;
			e->stroff = e->symoff + (long)e->syms;
		}
	}

	/* The size test.  A stride that does not divide the table, or a table
	 * that does not fit the file, means the guess was wrong -- and with
	 * a_stamp zero the guess is all there is, so try the other one. */
	if (e->syms) {
		int stride = (e->fmt == VO_AOUT_BSD) ? VO_NL_BSD : VO_NL_SYS3;

		if (e->syms % (uint32_t)stride || e->stroff > n) {
			int other = (e->fmt == VO_AOUT_BSD) ? VO_NL_SYS3 : VO_NL_BSD;

			if (!e->midtag && !(e->syms % (uint32_t)other) && e->stroff <= n
			    && !vo_badmag(e->fmt == VO_AOUT_BSD ? m16 : m32)) {
				e->fmt = (e->fmt == VO_AOUT_BSD) ? VO_AOUT_SYS3
								 : VO_AOUT_BSD;
				e->magic = (e->fmt == VO_AOUT_BSD) ? m32 : m16;
				e->stamp = (e->fmt == VO_AOUT_BSD) ? 0 : stamp;
			}
			else
				return 0;
		}
	}

	/* The header's declared extents must fit the file.  The size test above
	 * runs only when a_syms != 0; without this net, an a.out with a_syms == 0
	 * and a huge a_text is accepted, and a consumer (strip, objcopy, size)
	 * that trusts txtoff+a_text+a_data as a copy length reads -- or writes --
	 * off the end of the mapped file.  symoff = txtoff+text+data+trsize+drsize
	 * is the end of everything before the symbols, computed in 64-bit so the
	 * 32-bit header fields cannot wrap it. */
	if (e->symoff > n || e->stroff > n)
		return 0;

	return 1;
}

/* Relocation is the one place the two flavours agree.  Eight bytes: a longword
 * address, then r_symbolnum:24, r_pcrel:1, r_length:2, r_extern:1 packed into
 * the next longword.  System III names one of the four spare bits r_offset;
 * BSD leaves all four unused.  Same layout either way, so one decoder does. */
#define VO_RELSZ 8

struct vo_reloc {
	uint32_t address;
	uint32_t symbolnum;
	int	 pcrel, length, extern_, offset;
};

static inline void
vo_reloc_at(const unsigned char *d, long off, struct vo_reloc *r)
{
	uint32_t w = vo_le32(d + off + 4);

	r->address = vo_le32(d + off);
	r->symbolnum = w & 0xffffff;
	r->pcrel = (int)((w >> 24) & 1);
	r->length = (int)((w >> 25) & 3);
	r->extern_ = (int)((w >> 27) & 1);
	r->offset = (int)((w >> 28) & 1); /* System III only; spare in BSD */
}

static inline const char *
vo_fmt_name(enum vo_fmt f)
{
	switch (f) {
	case VO_AOUT_BSD:  return "a.out-bsd";
	case VO_AOUT_SYS3: return "a.out-sys3";
	case VO_ELF32:	   return "elf32-vax";
	default:	   return "unknown";
	}
}

/* Read symbol `i'.  Returns 0 past the end or on a name that cannot be
 * resolved.  The two flavours differ here more than anywhere: one indexes a
 * string table, the other carries eight bytes of name in the entry. */
static inline int
vo_sym_at(const unsigned char *d, long n, const struct vo_exec *e, long i,
	  struct vo_sym *s)
{
	int stride = (e->fmt == VO_ELF32)      ? VO_ELFSYMSZ
		     : (e->fmt == VO_AOUT_BSD) ? VO_NL_BSD
					       : VO_NL_SYS3;
	const unsigned char *p;
	long off = e->symoff + i * stride;

	if (i < 0 || off + stride > (long)(e->symoff + e->syms) || off + stride > n)
		return 0;

	if (e->fmt == VO_ELF32) {
		uint32_t nm = vo_le32(d + off);
		long k = 0;

		memset(s, 0, sizeof *s);
		s->value = vo_le32(d + off + 4);
		s->size = vo_le32(d + off + 8);
		s->type = (int)d[off + 12];  /* st_info: binding<<4 | type */
		s->other = (int)d[off + 13];
		s->desc = (int)vo_le16(d + off + 14); /* st_shndx */

		while (e->stroff + (long)nm + k < n && k < (long)sizeof s->name - 1
		       && d[e->stroff + nm + k])
			s->name[k] = (char)d[e->stroff + nm + k], k++;

		s->name[k] = 0;
		return 1;
	}

	p = d + off;
	memset(s, 0, sizeof *s);

	if (e->fmt == VO_AOUT_SYS3) {
		size_t k;

		for (k = 0; k < VO_S3_NAMSZ && p[k]; k++)
			s->name[k] = (char)p[k];

		s->name[k] = 0;
		s->type = p[8];
		s->other = (signed char)p[9];
		s->desc = (int)(int16_t)vo_le16(p + 10);
		s->value = vo_le32(p + 12);
		return 1;
	}

	{
		uint32_t strx = vo_le32(p), strsz;
		long k = 0;

		s->type = p[4];
		s->other = (signed char)p[5];
		s->desc = (int)(int16_t)vo_le16(p + 6);
		s->value = vo_le32(p + 8);

		if (e->stroff + 4 > n)
			return 0;

		strsz = vo_le32(d + e->stroff);

		if (e->stroff + (long)strsz > n)
			return 0;

		/* strx 0 means NO NAME, which is not an error: a stabs line
		 * entry (N_SLINE) carries a line number and an address and
		 * nothing else.  Rejecting it here made addr2line skip every
		 * line record while the named entries around it read fine --
		 * the debug information was present and invisible. */
		if (strx < 4 || strx >= strsz) {
			s->name[0] = 0;
			return 1;
		}

		while (e->stroff + (long)strx + k < n
		       && d[e->stroff + strx + k]
		       && k < (long)sizeof s->name - 1) {
			s->name[k] = (char)d[e->stroff + strx + k];
			k++;
		}

		s->name[k] = 0;
		return 1;
	}
}

static inline long
vo_nsyms(const struct vo_exec *e)
{
	int stride = (e->fmt == VO_ELF32)      ? VO_ELFSYMSZ
		     : (e->fmt == VO_AOUT_BSD) ? VO_NL_BSD
					       : VO_NL_SYS3;

	return (long)e->syms / stride;
}

/* ELF says what a symbol IS in st_shndx and st_info, where a.out packs both
 * into n_type.  Same letters out, read from different places -- which is the
 * reason this lives here rather than in each tool. */
static inline char
vo_typechar_elf(const struct vo_sym *s)
{
	int bind = (s->type >> 4) & 0xf;
	int shndx = s->desc;
	char c;

	/* Weak is tested BEFORE undefined: a weak undefined is `w', not `U'.
	 * The two say different things -- a `U' must be satisfied at link time
	 * and a `w' may simply stay zero -- so collapsing them loses the
	 * distinction the binding exists to record. */
	if (bind == VO_STB_WEAK) {
		/* A weak DATA object is V/v, a weak function (or untyped) is
		 * W/w -- the same split GNU nm makes; defined is upper case. */
		char wk = ((s->type & 0xf) == VO_STT_OBJECT) ? 'v' : 'w';

		return (shndx == VO_SHN_UNDEF) ? wk : (char)(wk - 'a' + 'A');
	}

	if (shndx == VO_SHN_UNDEF)
		return 'U';

	if (shndx == VO_SHN_COMMON)
		return 'C';

	if (shndx == VO_SHN_ABS)
		c = 'a';
	else
		c = 't'; /* refined by the caller if it reads section flags */

	return (bind == VO_STB_GLOBAL) ? (char)(c - 'a' + 'A') : c;
}

/* Which letter a defined ELF symbol deserves depends on the SECTION it lands
 * in -- executable, writable, or occupying no file space -- so this needs the
 * section headers, not just the entry. */
static inline char
vo_typechar_elf_sec(const unsigned char *d, long n, const struct vo_exec *e,
		    const struct vo_sym *s)
{
	char base = vo_typechar_elf(s);
	long sh;
	uint32_t ty, fl;

	/* Undefined, common, and the weak letters (W/w function, V/v object) are
	 * not section-refined -- their letter says all there is to say. */
	if (base == 'U' || base == 'C' || base == 'W' || base == 'w'
	    || base == 'V' || base == 'v')
		return base;

	if (s->desc == VO_SHN_ABS || s->desc <= 0 || s->desc >= e->shnum)
		return base;

	sh = e->shoff + (long)s->desc * e->shentsize;

	if (sh + VO_SHDRSZ > n)
		return base;

	ty = vo_le32(d + sh + 4);
	fl = vo_le32(d + sh + 8);

	if (ty == VO_SHT_NOBITS)
		base = 'b';
	else if (fl & VO_SHF_EXECINSTR)
		base = 't';
	else if (fl & VO_SHF_WRITE)
		base = 'd';
	else
		base = 'r'; /* allocated, read-only: rodata */

	return (((s->type >> 4) & 0xf) == VO_STB_GLOBAL)
		       ? (char)(base - 'a' + 'A')
		       : base;
}

/* The letter nm(1) prints: upper case for a global, lower for a local. */
static inline char
vo_typechar(const struct vo_sym *s)
{
	char c;

	if (s->type & VO_N_STAB)
		return '-'; /* debugger entry */

	/* N_FN (0x1f) has to be tested on the WHOLE byte before the N_TYPE mask
	 * (0x1e) is applied -- 0x1f & 0x1e == 0x1e, so a `case VO_N_FN' inside the
	 * switch is dead code and a file symbol falls through mislabelled (the old
	 * 4.2BSD nm bug).  N_FN carries the N_EXT bit, so it always renders `F'. */
	if ((s->type & 0xff) == VO_N_FN)
		return 'F';

	switch (s->type & VO_N_TYPE) {
	case VO_N_ABS:	c = 'a'; break;
	case VO_N_TEXT: c = 't'; break;
	case VO_N_DATA: c = 'd'; break;
	case VO_N_BSS:	c = 'b'; break;
	case VO_N_UNDF:
		/* undefined, but with a value: a common block, which DEFINES
		 * storage even though its type says undefined */
		return s->value ? 'C' : 'U';
	default:
		return '?'; /* a type this nm does not recognise */
	}

	return (s->type & VO_N_EXT) ? (char)(c - 'a' + 'A') : c;
}

#endif /* VAXOBJ_H */
