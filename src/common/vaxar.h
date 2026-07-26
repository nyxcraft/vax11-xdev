/*
 * vaxar.h -- the archive formats a VAX toolchain has to read, in one place.
 *
 * `ar' changed shape three times under UNIX and DEC shipped two of the results,
 * so a cross-toolchain that wants to open a 1979 library and a 1990 one needs
 * all of them.  Every constant below was read out of a distribution's own
 * <ar.h> or off the front of a real archive; where the two disagreed the bytes
 * won.  See src/vax11-ar/README.md for which release each belongs to and how
 * the boundary was established.
 *
 *   AR_OLD       32V, 3BSD.  A binary struct written straight to the file.
 *   AR_PORTABLE  4.0BSD onward, and every Ultrix.  The `!<arch>' form.
 *   AR_BSDEXT    4.4BSD, Net/2.  Portable, plus `#1/' for names over 16.
 *   AR_SYSV1     System V R1.  The transitional `<ar>' magic.
 *   AR_SYSV      System V R2 onward.  Portable, plus `/' names and `//'.
 *
 * The awkward one is AR_OLD, because it is a C struct rather than a format:
 * what is on the disk is whatever the compiler laid out, so the padding is
 * part of the ABI.  On the VAX, `long ar_date' has to start on a longword
 * boundary and char[14] does not end on one, hence two bytes of padding after
 * the name and two more after the uid/gid pair:
 *
 *      0  char ar_name[14]
 *     14  (2 pad)
 *     16  long ar_date
 *     20  char ar_uid
 *     21  char ar_gid
 *     22  (2 pad)
 *     24  int  ar_mode
 *     28  long ar_size          -- 32 bytes total
 *
 * Confirmed against 3BSD's own lib/liba.a: magic 65 ff 00 00, then "rand.o"
 * padded to 14, a 1979 date, mode 0100755, size 162, and the member's 0410
 * a.out magic exactly 36 bytes in.  The same struct on a PDP-11 is 26 bytes
 * with 16-bit ints and a two-byte magic -- System III's shipped libraries are
 * that, not this -- which is why AR_OLD here is named for the VAX and not for
 * the era.
 */
#ifndef VAXAR_H
#define VAXAR_H

#include <stdint.h>

enum ar_fmt {
	AR_UNKNOWN = 0,
	AR_OLD,	     /* 32V, 3BSD: binary header, magic 0177545 as an int */
	AR_PORTABLE, /* 4.0BSD..4.3BSD, all Ultrix: "!<arch>\n" */
	AR_BSDEXT,   /* 4.4BSD, Net/2: portable + "#1/" long names */
	AR_SYSV1,    /* System V R1: "<ar>" -- AT&T's own pax calls it s5r1 */
	AR_SYSV	     /* System V R2+: portable + "/" names + "//" string table */
};

#define AR_OLD_MAGIC   0177545 /* written as a 4-byte int on the VAX */
#define AR_OLD_HDRSZ   32      /* the padded struct above */
#define AR_OLD_NAMELEN 14

#define AR_MAGIC     "!<arch>\n"
#define AR_SMAGIC    8
#define AR_FMAG	     "`\n"
#define AR_HDRSZ     60 /* 16 + 12 + 6 + 6 + 8 + 10 + 2 */
#define AR_NAMELEN   16
#define AR_SYSV1MAG  "<ar>"
#define AR_SYSV1MAGZ 4

#define AR_EFMT1 "#1/" /* 4.4BSD long-name prefix */

/* The ASCII header, at its fixed offsets.  Fields are blank-padded and NOT
 * NUL-terminated -- reading one with strtol() straight out of the buffer works
 * only because a blank stops it, and writing one with sprintf() would plant a
 * NUL where the next field starts. */
#define ARH_NAME 0
#define ARH_DATE 16
#define ARH_UID	 28
#define ARH_GID	 34
#define ARH_MODE 40
#define ARH_SIZE 48
#define ARH_FMAG 58

/* One member, normalised across the formats so a caller need not care which it
 * came from.  `name' is NUL-terminated with the format's own decoration
 * removed: trailing blanks for portable, the trailing "/" System V adds, the
 * "#1/len" prefix 4.4BSD uses. */
struct ar_member {
	char	 name[256];
	long	 date;
	int	 uid, gid, mode;
	long	 size;	 /* the member's own bytes, excluding any padding */
	long	 offset; /* where those bytes start in the file */
	long	 next;	 /* where the next header starts */
	int	 is_symtab;
	int	 is_strtab;
};

/* A member is padded to an even offset in every one of these formats.  The pad
 * byte is not counted in ar_size, which is why the next header is at
 * offset + ((size + 1) & ~1) and not at offset + size. */
#define AR_PAD(n) (((n) + 1L) & ~1L)

const char *ar_fmt_name(enum ar_fmt f);

#endif /* VAXAR_H */
