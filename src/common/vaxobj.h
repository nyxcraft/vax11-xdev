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
 *   VO_ELF32      NetBSD 10/vax.  A different world; identified, not decoded
 *                 here.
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
};

/* one symbol, normalised */
struct vo_sym {
	char	 name[256];
	uint32_t value;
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

/* Decide what `d' is and fill in `e'.  `n' is the whole object's length, which
 * is what makes the "does the symbol table fit" test possible -- the strongest
 * discriminator available when a_stamp happens to be zero. */
static inline int
vo_detect(const unsigned char *d, long n, struct vo_exec *e)
{
	uint32_t m32, m16, stamp;
	long txt;

	memset(e, 0, sizeof *e);

	if (n >= 16 && d[0] == 0x7f && !memcmp(d + 1, "ELF", 3)) {
		e->fmt = VO_ELF32;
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
	else if (!vo_badmag(m16))
		e->fmt = VO_AOUT_SYS3;
	else
		return 0;

	e->magic = (e->fmt == VO_AOUT_BSD) ? m32 : m16;
	e->stamp = (e->fmt == VO_AOUT_BSD) ? 0 : stamp;
	txt = (e->magic == 0413) ? 1024 : VO_EXECSZ;
	e->txtoff = txt;
	e->symoff = txt + (long)e->text + (long)e->data + (long)e->trsize
		    + (long)e->drsize;
	e->stroff = e->symoff + (long)e->syms;

	/* The size test.  A stride that does not divide the table, or a table
	 * that does not fit the file, means the guess was wrong -- and with
	 * a_stamp zero the guess is all there is, so try the other one. */
	if (e->syms) {
		int stride = (e->fmt == VO_AOUT_BSD) ? VO_NL_BSD : VO_NL_SYS3;

		if (e->syms % (uint32_t)stride || e->stroff > n) {
			int other = (e->fmt == VO_AOUT_BSD) ? VO_NL_SYS3 : VO_NL_BSD;

			if (!(e->syms % (uint32_t)other) && e->stroff <= n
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
	int stride = (e->fmt == VO_AOUT_BSD) ? VO_NL_BSD : VO_NL_SYS3;
	const unsigned char *p;
	long off = e->symoff + i * stride;

	if (i < 0 || off + stride > (long)(e->symoff + e->syms) || off + stride > n)
		return 0;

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

		if (strx < 4 || strx >= strsz || e->stroff + (long)strsz > n)
			return 0;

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
	int stride = (e->fmt == VO_AOUT_BSD) ? VO_NL_BSD : VO_NL_SYS3;

	return (long)e->syms / stride;
}

/* The letter nm(1) prints: upper case for a global, lower for a local. */
static inline char
vo_typechar(const struct vo_sym *s)
{
	char c;

	if (s->type & VO_N_STAB)
		return '-'; /* debugger entry */

	switch (s->type & VO_N_TYPE) {
	case VO_N_ABS:	c = 'a'; break;
	case VO_N_TEXT: c = 't'; break;
	case VO_N_DATA: c = 'd'; break;
	case VO_N_BSS:	c = 'b'; break;
	case VO_N_FN:	c = 'f'; break;
	default:
		/* undefined, but with a value: a common block, which DEFINES
		 * storage even though its type says undefined */
		return s->value ? 'C' : 'U';
	}

	return (s->type & VO_N_EXT) ? (char)(c - 'a' + 'A') : c;
}

#endif /* VAXOBJ_H */
