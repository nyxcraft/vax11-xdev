/*	a.out.h	4.1	83/05/03	*/
/*
 * Cross-compile version for LP64 hosts reading/writing ILP32 (VAX) a.out
 * binaries.  long/unsigned long -> int32_t/uint32_t to match on-disk sizes.
 *
 * struct nlist retains the char *n_name union member for in-memory use;
 * struct nlist_disk is the 12-byte on-disk layout used for I/O.
 */

#include <stdint.h>

#define	DISK_NLIST_SIZE	12	/* on-disk sizeof(struct nlist): 4+1+1+2+4 */
#define	DISK_OFF_SIZE	4	/* on-disk sizeof(off_t) on VAX */
#define	VAX_LONG	4	/* sizeof(long) on VAX */

/*
 * Header prepended to each a.out file.
 */
struct exec {
	int32_t		a_magic;	/* magic number */
	uint32_t	a_text;		/* size of text segment */
	uint32_t	a_data;		/* size of initialized data */
	uint32_t	a_bss;		/* size of uninitialized data */
	uint32_t	a_syms;		/* size of symbol table */
	uint32_t	a_entry;	/* entry point */
	uint32_t	a_trsize;	/* size of text relocation */
	uint32_t	a_drsize;	/* size of data relocation */
};

#define	OMAGIC	0407		/* old impure format */
#define	NMAGIC	0410		/* read-only text */
#define	ZMAGIC	0413		/* demand load format */

#define	N_BADMAG(x) \
    (((x).a_magic)!=OMAGIC && ((x).a_magic)!=NMAGIC && ((x).a_magic)!=ZMAGIC)

#define	N_TXTOFF(x) \
	((x).a_magic==ZMAGIC ? 1024 : sizeof (struct exec))
#define N_SYMOFF(x) \
	(N_TXTOFF(x) + (x).a_text+(x).a_data + (x).a_trsize+(x).a_drsize)
#define	N_STROFF(x) \
	(N_SYMOFF(x) + (x).a_syms)

/*
 * Format of a relocation datum.
 */
struct relocation_info {
	int32_t	r_address;	/* address which is relocated */
	uint32_t r_symbolnum:24,/* local symbol ordinal */
		r_pcrel:1, 	/* was relocated pc relative already */
		r_length:2,	/* 0=byte, 1=word, 2=long */
		r_extern:1,	/* does not include value of sym referenced */
		:4;		/* nothing, yet */
};

/*
 * On-disk symbol table entry (12 bytes).
 */
struct nlist_disk {
	int32_t		nd_strx;
	unsigned char	nd_type;
	char		nd_other;
	short		nd_desc;
	uint32_t	nd_value;
};

/*
 * In-memory symbol table entry.
 * The union makes this larger than 12 bytes on LP64 hosts.
 */
struct	nlist {
	union {
		char	*n_name;	/* for use when in-core */
		int32_t	n_strx;		/* index into file string table */
	} n_un;
unsigned char	n_type;		/* type flag, i.e. N_TEXT etc; see below */
	char	n_other;	/* unused */
	short	n_desc;		/* see <stab.h> */
	uint32_t	n_value;	/* value of this symbol (or sdb offset) */
};
#define	n_hash	n_desc		/* used internally by ld */

#define	N_UNDF	0x0		/* undefined */
#define	N_ABS	0x2		/* absolute */
#define	N_TEXT	0x4		/* text */
#define	N_DATA	0x6		/* data */
#define	N_BSS	0x8		/* bss */
#define	N_COMM	0x12		/* common (internal to ld) */
#define	N_FN	0x1f		/* file name symbol */

#define	N_EXT	01		/* external bit, or'ed in */
#define	N_TYPE	0x1e		/* mask for all the type bits */

#define	N_STAB	0xe0		/* if any of these bits set, a SDB entry */

#define	N_FORMAT	"%08x"
